/* Stage 1 covert channel: two processes (fork), same core, shared mmap page.
 * The message travels ONLY through cache presence (Evict+Reload). The shared
 * `seq` counter is used just for turn-taking, not to carry data bits.
 *
 *   Parent  = receiver : evict slots, then time them -> decode byte
 *   Child   = sender   : touch slots for the 1-bits of each byte
 * Both pinned to core 1 so they share one L1. Both use the same PRNG seed so
 * the receiver knows ground truth and can report accuracy + throughput.
 *
 * Build & run on the board:
 *     gcc -O2 phase1_covert.c -o phase1_covert
 *     ./phase1_covert
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define N           2000            /* bytes to transmit                       */
#define NBITS       8
#define EVICT_BYTES (4*1024*1024)
#define LINE        64
#define THRESHOLD   100             /* < this cycles = cache hit               */
#define SEED        9999
#define CORE        1

static volatile uint8_t g_sink;

static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0,t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v = *p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink = v; return t1 - t0;
}
/*pin used for cpu affinity to associate a specific core to a process */
static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s);
    if (sched_setaffinity(0,sizeof(s),&s)) perror("setaffinity");
}

int main(void){
    size_t rsz = 8192; /*size of memory region that we want to allocate  */
    /*mmap() asks the operating system to create a memory mapping.
    region is a pointer to the start of the virtual adress memory region */
    void *region = mmap(NULL, rsz, PROT_READ|PROT_WRITE,
                        MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED){ perror("mmap"); return 1; }  
/* Our 8 KB region is simply a space in memory containing 8,192 initialized bytes.

Now we want to organize this space for two purposes:
- Synchronization between the future parent and child.
- Memory locations for our cache experiment.  
memset() fills the entire 8 KB region with bytes having the value 1. */
    memset(region, 1, rsz);
/* seq	The name of our new pointer.*
Originally, region is a void *, meaning that it does not specify the type of data to which it points.
We convert it to a uint64_t * because we want to use the first eight bytes of our memory region to store an integer./
    volatile uint64_t *seq = (volatile uint64_t*)region;   /*Creating the synchronization variable seq 
Both region and seq contain the same virtual starting address.
However, their types are different.*/
    volatile uint64_t *seq = (volatile uint64_t*)region;   /*Creating the synchronization variable seq */
    *seq = 0;
/* We are declaring an array of eight pointers.
The slot array does not contain the actual data. It contains the addresses of locations inside our shared memory region.
Why uint8_t *?
Because each pointer refers to a byte.
When performing pointer arithmetic with a uint8_t *, adding one moves the address forward by one byte*/
    volatile uint8_t *slot[NBITS];                         /* data lines, strided */
    for (int i=0;i<NBITS;i++) slot[i] = (volatile uint8_t*)region + 512*(i+1);
/* Creating the two processes
- he parent has its own seq pointer.
- The child has its own seq pointer.
- Both pointers refer to the same shared integer.*/
    pid_t pid = fork();
    if (pid < 0){ perror("fork"); return 1; }
/* working inside child process */
    if (pid == 0){
        /* ---------- SENDER (child) ---------- */
        pin(CORE); /* Assign the child to core 1 */
        srand(SEED); /*Initialize the random number generator with the seed 9999.*/
        /*Repeat the work 2,000 times because N = 2000.*/
        for (int i=0;i<N;i++){
            uint8_t byte = rand() & 0xFF; /*Generate a random byte containing eight bits.*/
            while (*seq != (uint64_t)(2*i+1)) sched_yield();   /* wait "go"      */
            __sync_synchronize();
            for (int b=0;b<NBITS;b++)
                if (byte & (1u<<b)) (void)*slot[b];            /* transmit       */
            __sync_synchronize();
            *seq = 2*i+2;                                      /* signal "done"  */
        }
        _exit(0); /* child  process is terminateed */
    }

    /* ---------- RECEIVER (parent) ---------- */
    /* assigning both processes to the same core 
    But remember, one core cannot execute both of these processes simultaneously on your platform.
    Linux switches between them.
    This is called a context switch.
    During a context switch, Linux saves the execution state of one process and restores the execution state of another.
   
   Even though the parent's code is written below the child's code in the file, the parent does not wait for the child to finish its entire work.
After fork(), they are independent processes.
The parent immediately skips the if block and continues its own execution. Meanwhile, the child enters the if block.
Because both use the same core, Linux alternates between them.
This is why we need synchronization using seq.*/
    pin(CORE);
    /*malloc(EVICT_BYTES);
Allocate 4 MB of private memory for the parent.
memset(evict,1,EVICT_BYTES);
Initialize every byte of this memory to 1.
srand(SEED);
Initialize the parent's random number generator with the same seed as the child so that we can compare experimental results against the expected values. */
    uint8_t *evict = malloc(EVICT_BYTES); memset(evict,1,EVICT_BYTES); 
    srand(SEED);
    int bit_err=0, byte_err=0;
    /* The parent starts a timer before its main loop.*/
    struct timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);

    for (int i=0;i<N;i++){
        uint8_t s=0;                                          /* evict slots     */
        for (size_t k=0;k<EVICT_BYTES;k+=LINE) s += evict[k];
        g_sink = s;
        __sync_synchronize();
        *seq = 2*i+1;                                         /* tell sender go  */
        while (*seq != (uint64_t)(2*i+2)) sched_yield();      /* wait sent       */
        __sync_synchronize();

        uint8_t recv = 0;                                     /* decode          */
        for (int b=0;b<NBITS;b++)
            if (time_access(slot[b]) < THRESHOLD) recv |= (1u<<b);
        
        /* Counting the errors and increasing bit err and byte err*/
        uint8_t truth = rand() & 0xFF;
        uint8_t diff = truth ^ recv;
        if (diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
        if (i<5) printf("byte %d: sent 0x%02X  recv 0x%02X  %s\n",
                        i, truth, recv, diff? "MISMATCH":"ok");
    }
    /*parent stops it after completing the 2,000 iterations.
    This is different from time_access(), which measures individual memory accesses in CPU cycles.*/
    clock_gettime(CLOCK_MONOTONIC,&t1);
    double secs = (t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;
    waitpid(pid,NULL,0);
/* to obtain some statistics*/
    long bits = (long)N*NBITS;
    printf("\n%d bytes across TWO processes (same core %d) via shared-memory Evict+Reload\n", N, CORE);
    printf("byte accuracy: %.2f%%   (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%   (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s   raw throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
