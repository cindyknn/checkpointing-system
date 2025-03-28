#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "checkpoint.h"

#define BUFSIZE 64

void
compress(int input, int output)
{
	int  current_char, prev_char, bytes_read, total_bytes;
	int  count;
	int  iter;
	char rbuf[BUFSIZE];
	char wbuf[128];

	total_bytes = read(input, rbuf, BUFSIZE);
	if (total_bytes == -1) {
		perror("read failed");
		return;
	}

	if (total_bytes == 0) {
		return; // If the file is empty, do nothing
	}

	prev_char = rbuf[0];
	count = 1;
	iter = 1;

	while (iter < total_bytes) {
		current_char = rbuf[iter % BUFSIZE];

		if (current_char == prev_char) {
			count++;
		} else {
			// Write the previous character and its count to the
			// output file
			int size = sprintf(wbuf, "%c%d", prev_char, count);

			if (write(output, wbuf, size) < size) {
				perror("short write");
				return;
			}

			prev_char = current_char; // Update previous character
			count = 1;		  // Reset the count
		}

		iter++;

		if ((iter % BUFSIZE) == 0) {
			// Read entire buffer, refill
			bytes_read = read(input, rbuf, BUFSIZE);
			if (bytes_read == -1) {
				perror("read failed");
				return;
			}

			total_bytes += bytes_read;
		}

		if ((iter % 2000) == 0) {
			checkpoint();
			delay();
		}
	}

	// File complete, write last character and its count
	int size = sprintf(wbuf, "%c%d", prev_char, count);

	if (write(output, wbuf, size) < size) {
		perror("short write");
	}
}

int
main(void)
{
	// Open the input file for reading
	int input = open("data.txt", O_RDONLY);
	if (input == -1) {
		perror("Error opening input file");
		return 1;
	}

	// Open the output file for writing
	int output = open("data.rle", O_WRONLY | O_APPEND | O_CREAT, 0644);
	if (output == -1) {
		perror("Error opening output file");
		close(input);
		return 1;
	}

	// Perform the compression
	compress(input, output);

	// Close the files
	close(input);
	close(output);

	printf("Compression completed successfully!\n");

	return 0;
}
