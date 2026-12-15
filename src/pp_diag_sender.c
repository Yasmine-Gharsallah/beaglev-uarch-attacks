/* pp_diag_sender.c — DIAGNOSTIC: do nothing but continuously evict data set 0
 * on core 1, so we can test whether a receiver on core 0 can SEE it via
 * Prime+Probe. No handshake, no data — just raw cross-core contention.
 *   gcc -O2 pp_diag_sender.c -o pp_diag_sender && ./pp_diag_sender
 * (run in the background while pp_diag_receiver measures; Ctrl-C / pkill to stop)
 */
#include "pp_common.h"
int main(void){
    pin(CORE_TX);
    if(pp_init()) return 1;
    fprintf(stderr,"[diag TX] hammering set 0 (offset 0x%zx) on core %d — pkill to stop\n",
        SET_OFF[0], CORE_TX);
    for(;;){ evict_set(0); }      /* just keep evicting set 0 forever */
    return 0;
}
