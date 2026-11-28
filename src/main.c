/* q2-mixtape: the app's server, or with "scan" its listening child, or with "covers" its covers'
 * child (scan.c), or with "mix" the mixes for another app (app.c's mix_main). */
#include "mixtape.h"
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "scan")) return scan_main(argc > 2 ? atoi(argv[2]) : 0);
    if (argc > 1 && !strcmp(argv[1], "covers")) return covers_main();
    if (argc > 1 && !strcmp(argv[1], "mix")) return mix_main(argc - 2, argv + 2);
    return serve();
}
