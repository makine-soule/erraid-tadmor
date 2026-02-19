CC = gcc
CFLAGS = -Wall -Wextra -Wno-format-truncation -std=c99 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Iinclude
LDFLAGS =

# Répertoires
SRC_DIR = src
INC_DIR = include

# Fichiers objets communs (modules partagés entre erraid et tadmor)
COMMON_OBJ = src/serialization.o src/timing.o src/task.o src/execution.o src/communication.o

# Exécutables
ERRAID = erraid
TADMOR = tadmor

.PHONY: all clean distclean

all: $(ERRAID) $(TADMOR)

# Compilation des objets
src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# Compilation d'erraid (démon avec gestion des requêtes)
$(ERRAID): src/erraid.o $(COMMON_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

# Compilation de tadmor (client avec requêtes consultatives)
$(TADMOR): src/tadmor.o $(COMMON_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

# Dépendances des headers
src/erraid.o: include/common.h include/task.h include/execution.h include/communication.h
src/tadmor.o: include/common.h include/communication.h include/timing.h
src/serialization.o: include/serialization.h
src/timing.o: include/timing.h include/serialization.h
src/task.o: include/task.h include/serialization.h include/common.h include/timing.h
src/execution.o: include/execution.h include/task.h include/serialization.h include/common.h
src/communication.o: include/communication.h include/serialization.h include/task.h include/common.h

clean:
	rm -f src/*.o

distclean: clean
	rm -f $(ERRAID) $(TADMOR)

