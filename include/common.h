#ifndef COMMON_H
#define COMMON_H

#include <stdbool.h>
#include <time.h>
#include <limits.h>
#include <stdint.h>
#include <endian.h>

// Constantes
#define DEFAULT_RUN_DIR "/tmp/%s/erraid"
#define TASKS_SUBDIR "tasks"

// Types de commandes
#define CMD_SIMPLE   0x5349  // 'SI'
#define CMD_SEQUENCE 0x5351  // 'SQ'
#define CMD_PIPELINE    0x504C  // 'PL'
#define CMD_CONDITIONAL 0x4946  // 'IF'

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#endif
