/**
 * @file    flash_test.h
 * @brief   Тест функций Flash-памяти MDR1206FI для SEGGER Flash Loader.
 *          Запускается из RAM (RAM_TCM_debug конфигурация).
 */

#ifndef FLASH_TEST_H
#define FLASH_TEST_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Запустить полный цикл тестов Flash.
 *
 * @note   Перед вызовом должны быть выполнены SystemInit() и DELAY_Init(),
 *         иначе задержки при программировании будут некорректными.
 *
 * @warning  Тест 4 (Mass Erase) стирает весь основной банк Flash (512 КБ).
 *           Чтобы пропустить его, закомментируйте #define RUN_MASS_ERASE_TEST
 *           в файле flash_test.c.
 */
void FlashTest_Run( void );

#ifdef __cplusplus
}
#endif

#endif /* FLASH_TEST_H */
