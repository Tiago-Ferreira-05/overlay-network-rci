CC = gcc
CFLAGS = -Wall -g

# Define source files and corresponding objects
SRC = OWR.c events.c commands.c
OBJ = $(SRC:.c=.o)
EXEC = owr

# Default target
all: $(EXEC)

# Link the objects to create the executable
$(EXEC): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^

# Compile source files into object files
%.o: %.c OWR.h
	$(CC) $(CFLAGS) -c $<

# Clean up build artifacts
clean:
	rm -f $(OBJ) $(EXEC)
