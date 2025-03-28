#ifndef SIO_H
#define SIO_H

#include <unistd.h>

/**
 * @brief prints `s` to stdout.
 *
 * Prints the string "s" to stdout using only functions that can be safely
 * called by a signal handler, and returns either the number of characters
 * printed or -1 if the string could not be printed.
 *
 * @param s a null-terminated string
 * @return the number of characters printed or -1 on failure.
 */
ssize_t sio_puts(const char s[]);

/**
 * @brief prints `s` to stdout then exits the program.
 *
 * Prints the string "s" to stdout using only functions that can be safely
 * called by a signal handler, and exits the program.
 *
 * @param s a null-terminated string
 */
void sio_error(const char s[]);

/**
 * @brief prints `v` to stdout.
 *
 * Prints the long "v" to stdout using only functions that can be safely called
 * by a signal handler, and returns either the number of characters printed or
 * -1 if the long could not be printed.
 *
 * @param v a long integer
 * @return the number of characters printed or -1 on failure.
 */
ssize_t sio_putl(long v);

/**
 * @brief prints `v` to stdout in hexadecimal.
 *
 * Prints the long "v" in hex to stdout using only functions that can be safely
 * called by a signal handler, and returns either the number of characters
 * printed or -1 if the long could not be printed.
 *
 * @param v an unsigned long integer
 * @return the number of characters printed or -1 on failure.
 */
ssize_t sio_puthex(unsigned long v);

/**
 * @brief prints a number with a label to stdout.
 *
 * Prints the label "label" followed by a ": " followed by the number "num" in
 * hexadecimal format followed by a newline to stdout using only functions that
 * can be safely called by a signal handler, and returns either the number of
 * characters printed or -1 if the label and number could not be printed.
 *
 * @param label a null-terminated string
 * @param num a long integer
 * @return the number of characters printed or -1 on failure.
 */
ssize_t sio_labelhex(const char *label, unsigned long num);

/*
 * Requires:
 *   The character array "s" is sufficiently large to store the ASCII
 *   representation of the long "v" in base "b".
 *
 * Effects:
 *   Converts a long "v" to a base "b" string, storing that string in the
 *   character array "s" (from K&R).  This function can be safely called by
 *   a signal handler.
 */
void sio_ltoa(long v, char s[], int b);

/**
 * @brief converts an unsigned long to a string.
 *
 * Converts a long "v" to a base "b" string, storing that string in the
 * character array "s" (from K&R).  This function can be safely called by a
 * signal handler.
 *
 * @param v a long integer
 * @param s a character array to store the string representation of `v`
 * @param b the base to convert `v` to
 */
void sio_ultoa(unsigned long v, char s[], int b);

/**
 * @brief signal safe assertion function.
 * 
 * The sio_assert macro works like the assert macro, but it uses the
 * __sio_assert function to print the assertion message.
 * 
 * @param expr the expression to evaluate
 * @return void
 */
void __sio_assert(const char *expr_str, const char *func, const char *file,
	int line);
    
#define sio_assert(expr) \
	((expr) ? (void)0 : __sio_assert(#expr, __func__, __FILE__, __LINE__))

#endif