// fm_version - the program's name and version, shown by Help > About and
// by the AmigaDOS Version command (the $VER string in main.c).
// major.minor.build: a release that only fixes things raises the build.
// Bump FM_VERSION and FM_DATE (dd.mm.yyyy) for each release.
#pragma once

#define FM_NAME    "File Manager"
#define FM_VERSION "1.4.1"
#define FM_DATE    "01.01.2027"

// The CPU this build is compiled for (task 7.2: three builds), and what it
// needs to run (About's "Runs on:"). Both accelerated builds start on any
// 68020: the 68040/68060 build is only tuned for those processors (its code
// has no 040/060-only instruction outside fm_hw's guarded probes), and
// main.c's start-up check tests for a 68020. The 68000 build fits 512K;
// the accelerated builds are about 400K, so they need 1MB.
#if defined(__mc68060__) || defined(__mc68040__)
#define FM_BUILD "68040/68060"
#define FM_NEEDS_CPU "68020 or better"
#define FM_NEEDS_SYS "Kickstart 1.3 or later, 1MB"
#elif defined(__mc68020__) || defined(__mc68030__)
#define FM_BUILD "68020/68030"
#define FM_NEEDS_CPU "68020 or better"
#define FM_NEEDS_SYS "Kickstart 1.3 or later, 1MB"
#else
#define FM_BUILD "68000"
#define FM_NEEDS_CPU "Any Amiga (68000 or better)"
#define FM_NEEDS_SYS "Kickstart 1.3 or later, 512K"
#endif
