
/**
 * @brief Checkpoints the application.
 *
 * If periodic checkpoints are not enabled, performs an application checkpoint
 * and returns 0.  If periodic checkpoints are enabled, does not perform a
 * checkpoint and returns -1.
 *
 * @return 0 on success or -1 if periodic checkpoints are enabled
 */
int checkpoint(void);

/**
 * @brief Delay the application for a little while
 * 
 * This function can be used to slow down the application and provide
 * time to use "Ctrl-C" to interrupt it in order to test restart.  Or
 * to make the application take long enough for timer interrupts to
 * checkpoint it.
 */
void delay(void);
