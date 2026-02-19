#ifndef SERIALIZATION_H
#define SERIALIZATION_H

#include <stdint.h>
#include <sys/types.h>


ssize_t read_all(int fd, void *buf, size_t count);
ssize_t write_all(int fd, const void *buf, size_t count);

// Lecture de données binaires
int read_binary_data(int fd, void **data_out, size_t *size_out);

// Écriture de données binaires
int write_binary_data(int fd, const void *data, size_t size);

// Lecture des types de base (big-endian)
int read_uint16(int fd, uint16_t *value);
int read_uint32(int fd, uint32_t *value);
int read_uint64(int fd, uint64_t *value);

// Lecture d'une string (LENGTH + DATA)
// Retourne la chaîne allouée, ou NULL en cas d'erreur
char* read_string(int fd);

// Lecture d'arguments (ARGC + ARGV[])
// Retourne le tableau argv (terminé par NULL), argc est mis à jour
char** read_arguments(int fd, int *argc);

// Écriture (pour plus tard, mais on les déclare)
int write_uint16(int fd, uint16_t value);
int write_uint32(int fd, uint32_t value);
// int write_uint64(int fd, uint64_t value);
int write_uint64(int fd, const uint64_t *value);
int write_string(int fd, const char *str);

#endif
