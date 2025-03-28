#include <stdio.h>
#include <stdlib.h>

#include "checkpoint.h"

int
main(void)
{
	int   arr_size = 1 << 10, i = 0;
	char *array = malloc(arr_size), c;

	if (array == NULL) {
		fprintf(stderr, "malloc failed\n");
		return (-1);
	}

	while (1 == 1) {
		if (i == arr_size) {
			if (arr_size == 1 << 28) {
				array[i - 1] = '\0';
				break;
			}

			arr_size *= 2;
			array = realloc(array, arr_size);
			if (array == NULL) {
				fprintf(stderr, "malloc failed\n");
				return (-1);
			}
			checkpoint();
		}

		c = i % 10 + '0';
		array[i++] = c;
	}

	printf("start array: %.10s\n", array);

	array += arr_size - 11;

	printf("end array:   %s\n", array);

	return (0);
}
