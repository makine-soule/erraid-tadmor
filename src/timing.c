#include "../include/timing.h"
#include "../include/serialization.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <endian.h>




// Lecture d'un timing depuis un fichier (13 octets: 8 + 4 + 1)
int read_timing_from_file(const char *path, timing_t *timing) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        perror("open timing file");
        return -1;
    }
    
    // Lire MINUTES (uint64)
    if (read_uint64(fd, &timing->minutes) < 0) {
        close(fd);
        return -1;
    }
    
    // Lire HOURS (uint32)
    if (read_uint32(fd, &timing->hours) < 0) {
        close(fd);
        return -1;
    }
    
    // Lire DAYSOFWEEK (uint8)
    ssize_t n = read(fd, &timing->daysofweek, 1);
    if (n != 1) {
        close(fd);
        return -1;
    }
    
    close(fd);
    return 0;
}


// Écriture d'un timing dans un fichier
int write_timing_to_file(const char *path, const timing_t *timing) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror("open timing file for writing");
        return -1;
    }
    
    // Écrire MINUTES (uint64, big-endian)
    uint64_t minutes_be = htobe64(timing->minutes);
    if (write(fd, &minutes_be, sizeof(uint64_t)) != sizeof(uint64_t)) {
        perror("write minutes");
        close(fd);
        return -1;
    }
    
    // Écrire HOURS (uint32, big-endian)
    uint32_t hours_be = htobe32(timing->hours);
    if (write(fd, &hours_be, sizeof(uint32_t)) != sizeof(uint32_t)) {
        perror("write hours");
        close(fd);
        return -1;
    }
    
    // Écrire DAYSOFWEEK (uint8)
    if (write(fd, &timing->daysofweek, 1) != 1) {
        perror("write daysofweek");
        close(fd);
        return -1;
    }
    
    close(fd);
    return 0;
}


// Vérifie si la tâche est abstraite
bool is_abstract_task(const timing_t *timing) {
    return (timing->minutes == 0 && timing->hours == 0 && timing->daysofweek == 0);
}
// Vérifie si un moment donné est valide
bool is_valid_time(const timing_t *timing, int min, int hour, int dow) {
    if (min < 0 || min > 59 || hour < 0 || hour > 23 || dow < 0 || dow > 6) {
        return false;
    }
    
    bool min_ok = (timing->minutes >> min) & 1;
    bool hour_ok = (timing->hours >> hour) & 1;
    bool dow_ok = (timing->daysofweek >> dow) & 1;
    
    return min_ok && hour_ok && dow_ok;
}

time_t calculate_next_execution(const timing_t *timing, time_t from) {
    if (is_abstract_task(timing)) {
        return -1;
    }
    
    // Partir de la minute courante (arrondir vers le bas)
    time_t search_start = (from / 60) * 60;
    
    // Chercher dans les 8 prochains jours
    for (int day = 0; day < 8; day++) {
        time_t day_start = search_start + (day * 86400);
        struct tm *tm_day = localtime(&day_start);
        
        int dow = tm_day->tm_wday;
        
        // Vérifier si ce jour est valide
        if (!((timing->daysofweek >> dow) & 1)) {
            continue;
        }
        
        // Parcourir les heures et minutes
        for (int h = 0; h < 24; h++) {
            if (!((timing->hours >> h) & 1)) {
                continue;
            }
            
            for (int m = 0; m < 60; m++) {
                if (!((timing->minutes >> m) & 1)) {
                    continue;
                }
                
                // Construire le timestamp pour cette minute
                struct tm tm_target;
                memset(&tm_target, 0, sizeof(tm_target));
                tm_target.tm_year = tm_day->tm_year;
                tm_target.tm_mon = tm_day->tm_mon;
                tm_target.tm_mday = tm_day->tm_mday;
                tm_target.tm_hour = h;
                tm_target.tm_min = m;
                tm_target.tm_sec = 0;
                tm_target.tm_isdst = -1;

                time_t candidate = mktime(&tm_target);
                
                // Accepter si >= from (première exécution) ou > from (suivantes)
                if (candidate >= from) {
                    return candidate;
                }
            }
        }
    }
    
    return -1;
}


// Affichage pour debug
void print_timing(const timing_t *timing) {
    if (is_abstract_task(timing)) {
        printf("- - -");
        return;
    }
    
    // Afficher les minutes (bits 0-59)
    uint64_t all_minutes_mask = (1ULL << 60) - 1;
    bool all_minutes = ((timing->minutes & all_minutes_mask) == all_minutes_mask);
    if (all_minutes) {
        printf("*");
    } else {
        bool first = true;
        int i = 0;
        while (i < 60) {
            if ((timing->minutes >> i) & 1) {
                if (!first) printf(",");
                first = false;
                
                int start = i;
                // Chercher la fin de la séquence
                while (i < 60 && ((timing->minutes >> i) & 1)) {
                    i++;
                }
                int end = i - 1;
                
                // Afficher sous forme de plage si au moins 3 éléments consécutifs
                if (end - start >= 2) {
                    printf("%d-%d", start, end);
                } else {
                    // Afficher individuellement
                    for (int j = start; j <= end; j++) {
                        if (j > start) printf(",");
                        printf("%d", j);
                    }
                }
            } else {
                i++;
            }
        }
    }
    
    printf(" ");
    
    // Afficher les heures (bits 0-23)
    bool all_hours = ((timing->hours & 0x00FFFFFF) == 0x00FFFFFF);
    if (all_hours) {
        printf("*");
    } else {
        bool first = true;
        int i = 0;
        while (i < 24) {
            if ((timing->hours >> i) & 1) {
                if (!first) printf(",");
                first = false;
                
                int start = i;
                while (i < 24 && ((timing->hours >> i) & 1)) {
                    i++;
                }
                int end = i - 1;
                
                if (end - start >= 2) {
                    printf("%d-%d", start, end);
                } else {
                    for (int j = start; j <= end; j++) {
                        if (j > start) printf(",");
                        printf("%d", j);
                    }
                }
            } else {
                i++;
            }
        }
    }
    
    printf(" ");
    
    // Afficher les jours (bits 0-6)
    bool all_days = ((timing->daysofweek & 0x7F) == 0x7F);
    if (all_days) {
        printf("*");
    } else {
        bool first = true;
        int i = 0;
        while (i < 7) {
            if ((timing->daysofweek >> i) & 1) {
                if (!first) printf(",");
                first = false;
                
                int start = i;
                while (i < 7 && ((timing->daysofweek >> i) & 1)) {
                    i++;
                }
                int end = i - 1;
                
                if (end - start >= 2) {
                    printf("%d-%d", start, end);
                } else {
                    for (int j = start; j <= end; j++) {
                        if (j > start) printf(",");
                        printf("%d", j);
                    }
                }
            } else {
                i++;
            }
        }
    }
}
