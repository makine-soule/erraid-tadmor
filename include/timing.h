#ifndef TIMING_H
#define TIMING_H

#include "common.h"
#include <stdint.h>
#include <stdbool.h>
#include <time.h>

typedef struct {
    uint64_t minutes;      // bitmap 60 bits (bit 0 = minute 0, ..., bit 59 = minute 59)
    uint32_t hours;        // bitmap 24 bits (bit 0 = heure 0, ..., bit 23 = heure 23)
    uint8_t daysofweek;    // bitmap 7 bits (bit 0 = dimanche, ..., bit 6 = samedi)
} timing_t;

// Lecture d'un timing depuis un fichier
int read_timing_from_file(const char *path, timing_t *timing);

// Écriture d'un timing dans un fichier :
int write_timing_to_file(const char *path, const timing_t *timing);

// Vérifications
bool is_abstract_task(const timing_t *timing);
bool is_valid_time(const timing_t *timing, int min, int hour, int dow);

// Calcul de la prochaine exécution
// Retourne le timestamp de la prochaine exécution, ou -1 si tâche abstraite
time_t calculate_next_execution(const timing_t *timing, time_t from);

// Affichage (pour debug)
void print_timing(const timing_t *timing);

#endif
