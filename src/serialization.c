#include "../include/serialization.h"
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <endian.h>
#include <errno.h>

// Après les includes, ajouter :

// Fonction helper pour lire exactement N octets
ssize_t read_all(int fd, void *buf, size_t count) {
    unsigned char *ptr = (unsigned char*)buf;
    size_t total = 0;
    
    while (total < count) {
        ssize_t n = read(fd, ptr + total, count - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;  // EOF
        total += n;
    }
    
    return (total == count) ? (ssize_t)total : -1;
}

// Fonction helper pour écrire exactement N octets
ssize_t write_all(int fd, const void *buf, size_t count) {
    const unsigned char *ptr = (const unsigned char*)buf;
    size_t total = 0;
    
    while (total < count) {
        ssize_t n = write(fd, ptr + total, count - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        total += n;
    }
    
    return total;
}


int read_uint16(int fd, uint16_t *value) {
    uint16_t val_be;
    if (read_all(fd, &val_be, sizeof(uint16_t)) < 0) {
        return -1;
    }
    *value = be16toh(val_be);
    return 0;
}

int read_uint32(int fd, uint32_t *value) {
    uint32_t val_be;
    if (read_all(fd, &val_be, sizeof(uint32_t)) < 0) {
        return -1;
    }
    *value = be32toh(val_be);
    return 0;
}

int read_uint64(int fd, uint64_t *value) {
    uint64_t val_be;
    if (read_all(fd, &val_be, sizeof(uint64_t)) < 0) {
        return -1;
    }
    *value = be64toh(val_be);
    return 0;
}

char* read_string(int fd) {
    uint32_t length;
    if (read_uint32(fd, &length) < 0) {
        return NULL;
    }
    
    if (length == 0) {
        char *empty = malloc(1);
        if (empty) empty[0] = '\0';
        return empty;
    }
    
    char *str = malloc(length + 1);
    if (!str) {
        return NULL;
    }
    
    // UTILISER read_all au lieu de read
    if (read_all(fd, str, length) < 0) {
        free(str);
        return NULL;
    }
    
    str[length] = '\0';
    return str;
}

// Lecture d'arguments (ARGC <uint32> + ARGV[0..ARGC-1] <string>)
char** read_arguments(int fd, int *argc_out) {
    uint32_t argc;
    if (read_uint32(fd, &argc) < 0) {
        return NULL;
    }
    
    if (argc == 0) {
        *argc_out = 0;
        return NULL;
    }
    
    // Allouer le tableau argv (+ NULL terminal)
    char **argv = malloc((argc + 1) * sizeof(char*));
    if (!argv) {
        return NULL;
    }
    
    // Lire chaque argument
    for (uint32_t i = 0; i < argc; i++) {
        argv[i] = read_string(fd);
        if (!argv[i]) {
            // Erreur : libérer ce qui a déjà été alloué
            for (uint32_t j = 0; j < i; j++) {
                free(argv[j]);
            }
            free(argv);
            return NULL;
        }
    }
    
    argv[argc] = NULL;  // Terminer avec NULL
    *argc_out = (int)argc;
    return argv;
}

// Lecture de données binaires (LENGTH <uint32> + DATA)
int read_binary_data(int fd, void **data_out, size_t *size_out) {
    uint32_t length;
    if (read_uint32(fd, &length) < 0) {
        return -1;
    }
    
    if (length == 0) {
        *data_out = NULL;
        *size_out = 0;
        return 0;
    }
    
    void *data = malloc(length);
    if (!data) {
        return -1;
    }
    
    if (read_all(fd, data, length) < 0) {
        free(data);
        return -1;
    }
    
    *data_out = data;
    *size_out = length;
    return 0;
}


int write_uint16(int fd, uint16_t value) {
    uint16_t val_be = htobe16(value);
    return (write_all(fd, &val_be, sizeof(uint16_t)) == sizeof(uint16_t)) ? 0 : -1;
}

int write_uint32(int fd, uint32_t value) {
    uint32_t val_be = htobe32(value);
    return (write_all(fd, &val_be, sizeof(uint32_t)) == sizeof(uint32_t)) ? 0 : -1;
}

int write_uint64(int fd, const uint64_t *value) {
    uint64_t val_be = htobe64(*value);
    return (write_all(fd, &val_be, sizeof(uint64_t)) == sizeof(uint64_t)) ? 0 : -1;
}


int write_string(int fd, const char *str) {
    uint32_t length = strlen(str);
    if (write_uint32(fd, length) < 0) {
        return -1;
    }
    if (length == 0) return 0;
    // UTILISER write_all au lieu de write
    return (write_all(fd, str, length) == (ssize_t)length) ? 0 : -1;
}

// Écriture de données binaires (LENGTH + DATA)
// NE PAS utiliser strlen() !
int write_binary_data(int fd, const void *data, size_t size) {
    if (write_uint32(fd, (uint32_t)size) < 0) {
        return -1;
    }
    if (size == 0) return 0;
    return (write_all(fd, data, size) == (ssize_t)size) ? 0 : -1;
}


