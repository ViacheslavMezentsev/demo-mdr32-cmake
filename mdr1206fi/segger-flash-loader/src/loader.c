/**
  * @file    loader.c
  * @brief   SEGGER Flash Loader для MDR1206FI (CHIP_ID=217).
  */

#include <stddef.h>
#include <stdint.h>
#include "MDR32VF0xI_config.h"
#include "MDR32VF0xI_utils.h"
#include "MDR32VF0xI_rst_clk.h"
#include "MDR32VF0xI_flash.h"
#include "core_csr.h"
#include "FlashOS.h"

#define BUILD_VERSION_STRING __DATE__ " " __TIME__

#ifdef ENABLE_LOADER_DEBUG
#include "SEGGER_RTT.h"
#include "flash_test.h"

// Пустые макросы UART-лога для Debug-сборки (используется RTT)
#define LOG_STR( s )
#define LOG_HEX( val )
#define LOG_NL()
#define LOG_MSG( s )
#define LOG_PARAM( name, val )
#define LOG_REG( name, val )

// SEGGER RTT: IP: localhost, PORT: 19021.
#define print( s )                  \
    SEGGER_RTT_WriteString( 0, s ); \
    DELAY_WaitMs( 1 )
#define println( s ) print( s "\n" )
#define printf( format, ... )                                          \
    SEGGER_RTT_printf( 0, ( const char* ) ( format ), ##__VA_ARGS__ ); \
    DELAY_WaitMs( 1 )
#else
#include "MDR32VF0xI_port.h"
#include "MDR32VF0xI_uart.h"

void Loader_UART_Init( void );
void Loader_UART_Puts( const char* s );
void Loader_UART_PutHex( uint32_t val );

// Макросы подробного логирования в UART для Release
#define LOG_STR( s )   Loader_UART_Puts( s )
#define LOG_HEX( val ) Loader_UART_PutHex( val )
#define LOG_NL()       Loader_UART_Puts( "\r\n" )
#define LOG_MSG( s )                \
    do                              \
    {                               \
        Loader_UART_Puts( s );      \
        Loader_UART_Puts( "\r\n" ); \
    } while ( 0 )
#define LOG_PARAM( name, val )              \
    do                                      \
    {                                       \
        Loader_UART_Puts( "  " name ": " ); \
        Loader_UART_PutHex( val );          \
        Loader_UART_Puts( "\r\n" );         \
    } while ( 0 )
#define LOG_REG( name, val )                       \
    do                                             \
    {                                              \
        Loader_UART_Puts( "  [REG] " name " = " ); \
        Loader_UART_PutHex( val );                 \
        Loader_UART_Puts( "\r\n" );                \
    } while ( 0 )

// Заглушки для совместимости, чтобы не ломать неиспользуемый код (например main)
#define print( s )            LOG_STR( s )
#define println( s )          LOG_MSG( s )
#define printf( format, ... ) ( void ) 0
#endif

// Прототипы функций SEGGER API для снятия варнингов -Wmissing-prototypes
struct SEGGER_FL_CMD_INFO;

/* Маркеры начала и конца секции BSS из скрипта линковщика */
extern uint32_t __bss_start;
extern uint32_t __bss_end;
int SEGGER_FL_Prepare( uint32_t P0, uint32_t P1, uint32_t P2 );
int SEGGER_FL_Restore( uint32_t P0, uint32_t P1, uint32_t P2 );
int SEGGER_FL_Erase( uint32_t SectorAddr, uint32_t SectorIndex, uint32_t NumSectors );
int SEGGER_FL_EraseChip( void );
int SEGGER_FL_Program( uint32_t DestAddr, uint32_t NumBytes, uint8_t* pSrcBuff );
int SEGGER_FL_CheckBlank( uint32_t Addr, uint32_t NumBytes, uint8_t BlankValue );
uint32_t SEGGER_FL_Verify( uint32_t Addr, uint32_t NumBytes, uint8_t* pData );
int SEGGER_FL_Read( uint32_t Addr, uint32_t NumBytes, uint8_t* pDestBuff );
uint32_t SEGGER_FL_CalcCRC( uint32_t CRC, uint32_t Addr, uint32_t NumBytes, uint32_t Polynom );
void SEGGER_FL_Start( volatile struct SEGGER_FL_CMD_INFO* pInfo );
void ClockConfig( void );

/** @brief  Чтение счетчика циклов.
 *  @retval Значение счетчика циклов.
 */
static inline uint64_t ReadCycleCount( void )
{
    uint32_t high1, low, high2;

    do
    {
        __asm volatile( "csrr %0, mcycleh" : "=r"( high1 ) );
        __asm volatile( "csrr %0, mcycle" : "=r"( low ) );
        __asm volatile( "csrr %0, mcycleh" : "=r"( high2 ) );
    } while ( high1 != high2 );

    return ( ( uint64_t ) high1 << 32 ) | low;
}

/** @brief  Преобразование количества циклов в миллисекунды.
 *  @param  cycles Количество циклов.
 *  @retval Время в миллисекундах, соответствующее заданному количеству циклов.
 */
static inline uint32_t CyclesToMilliseconds( uint64_t cycles )
{
    return ( uint32_t ) ( ( cycles + ( SystemCoreClock / 2000u ) ) / ( SystemCoreClock / 1000u ) );
}

static inline uint64_t MillisecondsToCycles( uint32_t ms )
{
    return ( uint64_t ) ms * SystemCoreClock / 1000u;
}

static inline uint64_t MicrosecondsToCycles( uint32_t us )
{
    return ( uint64_t ) us * SystemCoreClock / 1000000u;
}

static void Loader_DelayCycles( uint64_t cycles )
{
    const uint64_t start = ReadCycleCount();
    while ( ( uint64_t )( ReadCycleCount() - start ) < cycles )
    {
        __asm volatile( "nop" );
    }
}

static void Loader_WaitMs( uint32_t ms )
{
    Loader_DelayCycles( MillisecondsToCycles( ms ) );
}

static void Loader_WaitUs( uint32_t us )
{
    Loader_DelayCycles( MicrosecondsToCycles( us ) );
}

#define DELAY_WaitMs Loader_WaitMs
#define DELAY_WaitUs Loader_WaitUs

/**
@brief  Настройка тактирования от внешнего кварца 8 МГц через PLL.
@note   HSE (8 МГц) -> CPU_C1 -> PLLCPU (x4) -> CPU_C2 -> CPU_C3 (div1) -> HCLK
        Итоговая частота: 32 МГц.
        Согласно спецификации, для стабильной работы Flash требуются задержки
        (Wait States) при частотах > 25 МГц. На 32 МГц устанавливаем 1 цикл задержки.
*/
void ClockConfig( void )
{
    volatile uint32_t timeout;
    uint32_t temp;

    /* 1. Включаем HSE (режим генератора, 8 МГц кварц) */
    MDR_RST_CLK->HS_CONTROL = RST_CLK_HS_CONTROL_HSE_ON;

    timeout = 0x200000;

    while ( ( MDR_RST_CLK->CLOCK_STATUS & RST_CLK_FLAG_HSERDY ) == 0 )
    {
        if ( --timeout == 0 ) goto fallback_hsi;
    }

    /* 2. CPU_C1 = HSE */
    temp = MDR_RST_CLK->CPU_CLOCK;
    temp &= ~RST_CLK_CPU_CLOCK_CPU_C1_SEL_Msk;
    temp |= RST_CLK_CPU_C1_CLK_SRC_HSE;
    MDR_RST_CLK->CPU_CLOCK = temp;

    /* 3. Настройка PLL: Источник = CPU_C1, Множитель = x4 (8 МГц * 4 = 32 МГц) */
    temp = MDR_RST_CLK->PLL_CONTROL;
    temp &= ~( RST_CLK_PLL_CONTROL_PLL_CPU_SEL_Msk | RST_CLK_PLL_CONTROL_PLL_CPU_MUL_Msk );
    temp |= RST_CLK_PLLCPU_CLK_SRC_CPU_C1 | ( 3 << RST_CLK_PLL_CONTROL_PLL_CPU_MUL_Pos );
    MDR_RST_CLK->PLL_CONTROL = temp;

    /* 4. Запуск PLL */
    MDR_RST_CLK->PLL_CONTROL |= RST_CLK_PLL_CONTROL_PLL_CPU_ON;

    /* 5. Ожидание захвата PLL */
    timeout = 0x300000;

    while ( ( MDR_RST_CLK->CLOCK_STATUS & RST_CLK_FLAG_PLLCPURDY ) == 0 )
    {
        if ( --timeout == 0 ) goto fallback_hse;
    }

    /* 6. Устанавливаем 1 цикл задержки (Wait State) для стабильной работы Flash на частоте 32 МГц */
    FLASH_SetLatency( FLASH_LATENCY_CYCLE_1 );

    /* 7. Переключение HCLK на PLL */
    temp = MDR_RST_CLK->CPU_CLOCK;
    temp &= ~( RST_CLK_CPU_CLOCK_CPU_C2_SEL_Msk | RST_CLK_CPU_CLOCK_CPU_C3_SEL_Msk | RST_CLK_CPU_CLOCK_HCLK_SEL_Msk );
    temp |= RST_CLK_CPU_C2_CLK_SRC_PLLCPU | RST_CLK_CPU_C3_PRESCALER_DIV_1 | RST_CLK_CPU_HCLK_CLK_SRC_CPU_C3;
    MDR_RST_CLK->CPU_CLOCK = temp;

    /* Критично: обновляем системную переменную ДО инициализации задержек */
    SystemCoreClockUpdate();
    LOG_PARAM( "SystemCoreClock (Final)", SystemCoreClock );
    return;

fallback_hse:
    MDR_RST_CLK->CPU_CLOCK =
        ( RST_CLK_CPU_C2_CLK_SRC_CPU_C1 | RST_CLK_CPU_C3_PRESCALER_DIV_1 | RST_CLK_CPU_HCLK_CLK_SRC_CPU_C3 );
    SystemCoreClockUpdate();
    LOG_MSG( "FALLBACK: HSE 8MHz (PLL failed)" );
    return;

fallback_hsi:
    MDR_RST_CLK->CPU_CLOCK = ( RST_CLK_CPU_C1_CLK_SRC_HSI | RST_CLK_CPU_C2_CLK_SRC_CPU_C1 |
                               RST_CLK_CPU_C3_PRESCALER_DIV_1 | RST_CLK_CPU_HCLK_CLK_SRC_CPU_C3 );
    MDR_RST_CLK->HS_CONTROL &= ~RST_CLK_HS_CONTROL_HSE_ON;
    SystemCoreClockUpdate();
    LOG_MSG( "FALLBACK: HSI 8MHz (HSE failed)" );
    return;
}

/** @brief  Точка входа в программу.
 * @param  None
 * @return None
 */
int main( void )
{
#ifdef ENABLE_LOADER_DEBUG
    SEGGER_FL_Prepare( 0, 0, 0 );
    SEGGER_FL_Restore( 0, 0, 0 );

    // Первым делом — инициализация RTT, ещё до SEGGER_FL_*
    SEGGER_RTT_Init();

    // Настраиваем терминал 0 для работы в неблокирующем режиме.
    SEGGER_RTT_ConfigUpBuffer( 0, NULL, NULL, 0, SEGGER_RTT_MODE_NO_BLOCK_TRIM );

    println( "SEGGER Real-Time-Terminal Sample" );

    // Версия компилятора GCC.
    printf( "  Compiler: GCC %d.%d.%d\n", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__ );

    // ВАЖНО: используем целочисленное деление — на RISC-V без FPU
    // double-литерал 1E6 вызывает ошибки soft-float при -nostartfiles.
    printf( "  MDR1206FI SYSCLK = %u MHz\n", ( unsigned ) ( SystemCoreClock / 1000000u ) );

    // Дата и время сборки (стандартные макросы препроцессора).
    printf( "  Build Date:    %s\n", __DATE__ );
    printf( "  Build Time:    %s\n", __TIME__ );

    // Запускаем полный цикл тестов Flash.
    FlashTest_Run();
#endif

    while ( 1 )
    {
    }
}

/* -----------------------------------------------------------------------------
    Параметры памяти Flash MDR1206FI
    ----------------------------------------------------------------------------- */

/** @brief Размер страницы Flash (4 КБ) */
#define MEM_FLASH_PAGE_SIZE ( ( uint32_t ) ( 0x1000UL ) ) /* 4096 байт */

/** @brief Размер слова Flash (4 байта, для чтения/записи) */
#define MEM_FLASH_WORD_SIZE ( ( uint32_t ) ( 4UL ) )

/* -----------------------------------------------------------------------------
    Тайминги операций Flash согласно спецификации MDR1206FI-041-073.pdf
    ----------------------------------------------------------------------------- */

/** @brief Минимальная задержка перед установкой NVSTR (Tnvs >= 5 мкс) */
#define FLASH_DELAY_TNVS_US     FLASH_TNVS_US

/** @brief Задержка перед установкой YE при программировании (Tpgs >= 10 мкс) */
#define FLASH_DELAY_TPGS_US     FLASH_TPGS_US

/** @brief Время программирования одного слова (Tprog = 20-40 мс, используем максимум) */
#define FLASH_DELAY_TPROG_US    50U

/** @brief Время стирания страницы (Terse = 20-40 мс, используем максимум) */
#define FLASH_DELAY_TERASE_MS   40U

/** @brief Время восстановления после операции (Trcv >= 10 мкс) */
#define FLASH_DELAY_TRCV_US     FLASH_TRCV_US

/** @brief Задержка перед сбросом NVSTR (Tnvh >= 5 мкс) */
#define FLASH_DELAY_TNVH_US     FLASH_TNVH_US

/** @brief Минимальная задержка смены адреса при пакетной записи (Tadh >= 20 нс) */
#define FLASH_DELAY_TADH_NS     20U

/* -----------------------------------------------------------------------------
    SEGGER Flash Loader API (реализация через прямую работу с регистрами)
    ----------------------------------------------------------------------------- */

#ifndef ENABLE_LOADER_DEBUG
/**
 * @brief  Настройка UART1, включение LED на PD15 и выдача тестовых импульсов на PA6.
 * @param  None
 * @return None
 */
SECTION_PRGCODE void Loader_UART_Init( void )
{
    PORT_InitTypeDef PORT_InitStructure;
    UART_InitTypeDef UART_InitStructure;

    /* 1. Включаем тактирование портов B и D */
    RST_CLK_PCLKCmd( RST_CLK_PCLK_PORTB | RST_CLK_PCLK_PORTD, ENABLE );

    /* 2. Настраиваем PD15 как выход и включаем светодиод (Индикация работы SFL) */
    PORT_StructInit( &PORT_InitStructure );
    PORT_InitStructure.PORT_Pin = PORT_PIN_15;
    PORT_InitStructure.PORT_Mode = PORT_MODE_DIGITAL;
    PORT_InitStructure.PORT_Direction = PORT_DIRECTION_OUTPUT;
    PORT_InitStructure.PORT_Function = PORT_FUNCTION_PORT;
    PORT_InitStructure.PORT_Power = PORT_POWER_NOMINAL_UPTO_2mA;
    PORT_Init( MDR_PORTD, &PORT_InitStructure );
    PORT_SetBits( MDR_PORTD, PORT_PIN_15 );

    /* 3. Настраиваем тактирование для UART1 (Аналогично примеру main.c) */
    RST_CLK_PER1_C2_ClkSelection( RST_CLK_PER1_C2_CLK_SRC_CPU_C1 );
    RST_CLK_PER1_C2_SetPrescaler( RST_CLK_PER1_C2_UART1, RST_CLK_PER1_PRESCALER_DIV_1 );
    RST_CLK_PER1_C2_Cmd( RST_CLK_PER1_C2_UART1, ENABLE );
    RST_CLK_PCLKCmd( RST_CLK_PCLK_UART1, ENABLE );

    /* 4. Переводим PB0 на функцию UART TX */
    PORT_InitStructure.PORT_Pin = PORT_PIN_0;
    PORT_InitStructure.PORT_Mode = PORT_MODE_DIGITAL;
    PORT_InitStructure.PORT_Direction = PORT_DIRECTION_OUTPUT;
    PORT_InitStructure.PORT_Function = PORT_FUNCTION_MAIN;
    PORT_Init( MDR_PORTB, &PORT_InitStructure );

    /* 5. Инициализация UART1: 460800 8-N-1 */
    UART_DeInit( MDR_UART1 );
    UART_StructInit( &UART_InitStructure );
    UART_InitStructure.UART_BaudRate = 460800;
    UART_InitStructure.UART_Mode = UART_MODE_TX; /* В загрузчике нужен только TX */
    UART_InitStructure.UART_WordLength = UART_WORD_LENGTH_8BIT;
    UART_InitStructure.UART_StopBits = UART_STOP_BITS_1BIT;
    UART_InitStructure.UART_Parity = UART_PARITY_NONE;
    UART_InitStructure.UART_HardwareFlowControl = UART_HARDWARE_FLOW_CONTROL_NONE;
    UART_Init( MDR_UART1, &UART_InitStructure );

    UART_Cmd( MDR_UART1, ENABLE );
}

/**
 * @brief  "Тихий" вывод нуль-терминированной строки.
 *         Если буфер переполнен и не очищается, функция сдастся по таймауту,
 *         чтобы загрузчик J-Link не завис окончательно.
 * @param  s Указатель на строку.
 * @return None
 */
SECTION_PRGCODE void Loader_UART_Puts( const char* s )
{
    uint32_t timeout;

    while ( *s )
    {
        timeout = 0xFFFF;

        while ( ( UART_GetFlagStatus( MDR_UART1, UART_FLAG_TXFF ) == SET ) && timeout )
        {
            timeout--;
        }

        if ( !timeout ) break;

        UART_SendData( MDR_UART1, ( uint16_t ) *s++ );
    }
}

/**
 * @brief  "Тихий" вывод 32-битного HEX значения.
 * @param  val Значение для вывода.
 * @return None
 */
SECTION_PRGCODE void Loader_UART_PutHex( uint32_t val )
{
    int i;
    char c;
    uint32_t timeout;

    Loader_UART_Puts( "0x" );

    for ( i = 28; i >= 0; i -= 4 )
    {
        c = ( char ) ( ( val >> i ) & 0xF );

        c = ( char ) ( c + ( ( c < 10 ) ? '0' : ( 'A' - 10 ) ) );

        timeout = 0xFFFF;

        while ( ( UART_GetFlagStatus( MDR_UART1, UART_FLAG_TXFF ) == SET ) && timeout )
        {
            timeout--;
        }

        if ( !timeout ) break;

        UART_SendData( MDR_UART1, ( uint16_t ) c );
    }
}
#endif

/**
 * @brief   Подготовка загрузчика (инициализация тактирования, задержек и разблокировка контроллера).
 * @details Обязательная функция SEGGER Flash Loader API. Выполняет:
 *          - Очистку BSS секции (J-Link не инициализирует неинициализированные данные)
 *          - Инициализацию системных настроек (SystemInit)
 *          - Настройку тактирования (ClockConfig) для обеспечения требуемой частоты CPU
 *          - Включение тактирования Flash-контроллера
 *          - Настройку точных задержек через аппаратный счетчик циклов RISC-V
 *          - Разблокировку регистрового доступа к Flash (ключ 0x8AAA5551)
 *          - Переключение Flash-контроллера в режим программирования (CON=1)
 * @param   PreparePara0 Зарезервировано (всегда 0).
 * @param   PreparePara1 Зарезервировано (всегда 0).
 * @param   PreparePara2 Зарезервировано (всегда 0).
 * @return  0 при успехе, < 0 в случае ошибки.
 * @note    После выполнения Flash-контроллер готов к операциям Erase/Program/Verify.
 *          Код выполняется из RAM, так как в режиме CON=1 Flash недоступна для чтения.
 */
SECTION_PRGCODE int SEGGER_FL_Prepare( uint32_t PreparePara0, uint32_t PreparePara1, uint32_t PreparePara2 )
{
    uint32_t* pBss;

    ( void ) PreparePara0;
    ( void ) PreparePara1;
    ( void ) PreparePara2;

    /* Очистка BSS (J-Link загружает только код и инициализированные данные, BSS содержит мусор) */
    for ( pBss = &__bss_start; pBss < &__bss_end; pBss++ )
    {
        *pBss = 0;
    }

    /* Инициализация базовых системных настроек */
    SystemInit();
    ClockConfig();
    SystemCoreClockUpdate();

    /* Включаем тактирование Flash-контроллера (PER2_CLOCK[3]) */
    RST_CLK_PCLKCmd( RST_CLK_PCLK_FLASH, ENABLE );

    /* Включаем аппаратный счётчик циклов (mcycle) для точных задержек на RISC-V.
    SDK-примеры используют DELAY_MODE_CYCLE_COUNTER, поэтому делаем то же самое.
    Это должно дать стабильные 10/40 мс задержки, независимо от загрузчика и исполнения из RAM. */
    DELAY_Init( DELAY_MODE_CYCLE_COUNTER );

#ifndef ENABLE_LOADER_DEBUG
    /* Включаем LED, выдаем импульсы и инициализируем UART1 */
    Loader_UART_Init();

    LOG_MSG( "\r\n\r\n=== SFL: Prepare ===" );
    LOG_PARAM( "ALGO_VERSION", ALGO_VERSION );
    LOG_STR( "BUILD_VERSION: " BUILD_VERSION_STRING "\r\n" );
    LOG_PARAM( "SystemCoreClock", SystemCoreClock );
    LOG_PARAM( "SystemCoreClock MHz", SystemCoreClock / 1000000u );
    LOG_MSG( "  WARNING: If SystemCoreClock < 15MHz, timing delays may be insufficient!" );
    uint32_t chip_id = ( MDR_FLASH->CHIP_ID_CTRL & FLASH_CHIP_ID_CTRL_CHIP_ID_Msk ) >> FLASH_CHIP_ID_CTRL_CHIP_ID_Pos;
    LOG_PARAM( "CHIP_ID", chip_id );
    if (chip_id != 217) {
        LOG_MSG( "  WARNING: CHIP_ID != 217, loader may not be compatible!" );
    }
    LOG_PARAM( "DELAY mode", DELAY_MODE_CYCLE_COUNTER );
    LOG_REG( "MDR_FLASH->KEY (Start)", MDR_FLASH->KEY );
    LOG_REG( "MDR_FLASH->CMD (Start)", MDR_FLASH->CMD );

    /* Тест задержки без flash-операций для проверки DELAY_WaitMs */
    {
        const uint32_t delay_const_ms = DELAY_CYCLE_COUNTER_GET_CONST_MS(SystemCoreClock);
        const uint32_t delay_ticks = DELAY_GET_TICKS_MS(10, delay_const_ms);
        LOG_PARAM( "Test delay const_ms", delay_const_ms );
        LOG_PARAM( "Test delay ticks", delay_ticks );
        const uint64_t test_start = ReadCycleCount();
        DELAY_WaitMs( 10 ); /* 10 мс тест */
        const uint64_t test_end = ReadCycleCount();
        const uint64_t test_cycles = test_end - test_start;
        LOG_PARAM( "Test delay 10ms cycles", ( uint32_t ) test_cycles );
        LOG_PARAM( "Test delay 10ms ms", CyclesToMilliseconds( test_cycles ) );
    }

    /* Sanity-check для mcycle: проверить, движется ли счётчик */
    {
        const uint64_t sanity_start = ReadCycleCount();
        for ( volatile uint32_t i = 0; i < 100000; i++ ) { /* ~3 мс на 32 МГц */ }
        const uint64_t sanity_end = ReadCycleCount();
        const uint64_t sanity_cycles = sanity_end - sanity_start;
        LOG_PARAM( "Sanity cycles (100k loops)", ( uint32_t ) sanity_cycles );
        LOG_PARAM( "Sanity ms (100k loops)", CyclesToMilliseconds( sanity_cycles ) );
        if ( sanity_cycles < 1000 ) { /* < 1 мс — подозрительно мало */
            LOG_MSG( "  WARNING: mcycle may not be working properly!" );
        }
    }
#endif

    /* Разблокировка доступа к регистрам Flash (запись ключа 0x8AAA5551) */
    FLASH_SetRegistersLock( RESET );

    /* КРИТИЧНО: переключаем Flash-контроллер в режим регистрового управления.
    Без CON=1 все последующие записи XE/NVSTR/YE/ERASE/PROG в CMD
    игнорируются — Flash остаётся в AHB-режиме. Безопасно, т.к. код
    выполняется из RAM (не из Flash). Delay[2:0] сохраняем из CMD (001 для 32 МГц). */
    MDR_FLASH->CMD |= FLASH_CMD_CON | FLASH_CMD_TMR;

#ifndef ENABLE_LOADER_DEBUG
    LOG_REG( "MDR_FLASH->KEY (After Unlock)", MDR_FLASH->KEY );
    LOG_REG( "MDR_FLASH->CMD (After Unlock)", MDR_FLASH->CMD );
    if ( ( MDR_FLASH->CMD & FLASH_CMD_CON ) == FLASH_CMD_CON )
    {
        LOG_MSG( "  -> CON bit set" );
    }
    else
    {
        LOG_MSG( "  -> WARNING: CON bit not set" );
    }
    LOG_MSG( "  -> Controller Unlocked" );
    LOG_MSG( "  -> Ready for Erase/Program operations" );
#endif

    return 0;
}

/**
 * @brief   Восстановление состояния после операций с Flash (блокировка контроллера).
 *          Обязательная функция. Вызывается последней.
 * @param   RestorePara0 Зарезервировано (всегда 0).
 * @param   RestorePara1 Зарезервировано (всегда 0).
 * @param   RestorePara2 Зарезервировано (всегда 0).
 * @return  0 при успехе, < 0 в случае ошибки.
 */
SECTION_PRGCODE int SEGGER_FL_Restore( uint32_t RestorePara0, uint32_t RestorePara1, uint32_t RestorePara2 )
{
    ( void ) RestorePara0;
    ( void ) RestorePara1;
    ( void ) RestorePara2;

    LOG_MSG( "\n--- SFL: Restore ---" );
    LOG_REG( "MDR_FLASH->CMD (Start)", MDR_FLASH->CMD );

    /* Возвращаем контроллер в рабочий режим (сбрасываем бит CON) */
    MDR_FLASH->CMD = FLASH_CMD_TMR;

    /* 1. Сначала переключаем шину обратно на HSI (8 МГц) */
    RST_CLK_HCLK_ClkSelection( RST_CLK_CPU_HCLK_CLK_SRC_HSI );

    /* Ожидание стабилизации шины (volatile цикл) */
    for ( volatile int k = 0; k < 200; k++ )
    {
    }

    /* 2. Безопасно снижаем задержку Flash до 0 Wait States (пока контроллер разблокирован!) */
    MDR_FLASH->CMD = FLASH_CMD_TMR;

    /* 3. Блокировка доступа к регистрам Flash (запись ключа 0x00000000) */
    FLASH_SetRegistersLock( SET );

    LOG_REG( "MDR_FLASH->CMD (End)", MDR_FLASH->CMD );
    LOG_REG( "MDR_FLASH->KEY (End)", MDR_FLASH->KEY );
    LOG_MSG( "\n" );

#ifndef ENABLE_LOADER_DEBUG
    /* Ожидаем завершения отправки логов в UART перед изменением тактирования */
    while ( UART_GetFlagStatus( MDR_UART1, UART_FLAG_BUSY ) == SET )
    {
    }
#endif

    /* 4. Отключаем разгонные генераторы */
    RST_CLK_CPU_PLL_Cmd( DISABLE );
    RST_CLK_HSE_Cmd( DISABLE );

    SystemCoreClockUpdate();

    return 0;
}


/**
 * @brief   Стирание одного сектора (страницы) Flash-памяти.
 *          Обязательная функция.
 * @param   SectorAddr  Адрес начала стираемого сектора (должен быть выровнен).
 * @param   SectorIndex Индекс сектора (начиная с 0).
 * @param   NumSectors  Количество секторов для стирания.
 * @return  0 при успехе, 1 при ошибке.
 */
/* ========================================================================
   ПРЯМАЯ РАБОТА С FLASH (реализация согласно спецификации MDR1206FI-041-073.pdf)
   ======================================================================== */

/**
 * @brief   Стирание одной страницы (4 КБ) Flash-памяти в регистровом режиме.
 * @details Реализует алгоритм стирания страницы согласно спецификации для CHIP_ID=217.
 *          Выполняется в два этапа: установка адреса и битов управления,
 *          затем подача высокого напряжения на время Terase.
 * @param   Addr Адрес начала страницы (должен быть выровнен по 4 КБ).
 * @note    Функция работает только в режиме программирования (CON=1).
 *          После операции требуется задержка Trcv для восстановления.
 */
SECTION_PRGCODE __attribute__( ( noinline ) ) static void Flash_ErasePage_Direct( uint32_t Addr )
{
    uint32_t cmd_base = MDR_FLASH->CMD & ( FLASH_CMD_CON | 0x38 | FLASH_CMD_TMR );

    MDR_FLASH->ADR = Addr;
    MDR_FLASH->CMD = cmd_base | FLASH_CMD_XE | FLASH_CMD_ERASE;
    DELAY_WaitUs( FLASH_DELAY_TNVS_US ); /* Tnvs >= 5 мкс */

    MDR_FLASH->CMD |= FLASH_CMD_NVSTR;
    {
        static uint8_t first_erase_delay = 1;
        if ( first_erase_delay )
        {
            const uint32_t delay_const_ms = DELAY_PROGRAM_GET_CONST_MS( SystemCoreClock );
            const uint32_t delay_ticks = DELAY_GET_TICKS_MS( FLASH_DELAY_TERASE_MS, delay_const_ms );
            LOG_PARAM( "First erase delay ticks", delay_ticks );
            const uint64_t delay_start = ReadCycleCount();
            DELAY_WaitMs( FLASH_DELAY_TERASE_MS ); /* Terase = 40 мс (максимум из спецификации) */
            const uint64_t delay_end = ReadCycleCount();
            const uint64_t delay_cycles = delay_end - delay_start;
            LOG_PARAM( "First erase delay cycles", ( uint32_t ) delay_cycles );
            LOG_PARAM( "First erase delay ms", CyclesToMilliseconds( delay_cycles ) );
            first_erase_delay = 0;
        }
        else
        {
            DELAY_WaitMs( FLASH_DELAY_TERASE_MS );
        }
    }

    MDR_FLASH->CMD &= ~FLASH_CMD_ERASE;
    DELAY_WaitUs( FLASH_DELAY_TNVH_US ); /* Tnvh >= 5 мкс */
    MDR_FLASH->CMD &= ~( FLASH_CMD_XE | FLASH_CMD_NVSTR );
    DELAY_WaitUs( FLASH_DELAY_TRCV_US ); /* Trcv >= 10 мкс */

    MDR_FLASH->CMD = cmd_base;
}

/**
 * @brief   Стирание всей Flash-памяти (Mass Erase) в регистровом режиме.
 * @details Реализует алгоритм полного стирания Flash согласно спецификации.
 *          Выполняется в два этапа для каждого блока (основная и информационная память).
 * @note    При стирании информационной памяти автоматически стирается и основная.
 *          Функция работает только в режиме программирования (CON=1).
 */
SECTION_PRGCODE __attribute__( ( noinline ) ) static void Flash_EraseChip_Direct( void )
{
    uint32_t cmd_base = MDR_FLASH->CMD & ( FLASH_CMD_CON | 0x38 | FLASH_CMD_TMR );

    for ( uint32_t block = 0; block < 2; block++ )
    {
        /* Установка адреса для блока: ADR[18] и ADR[13] определяют блок */
        MDR_FLASH->ADR = ( block << FLASH_ADR_MAIN_BLOCK_Pos ) | ( block << FLASH_ADR_INFO_BLOCK_Pos );
        MDR_FLASH->CMD = cmd_base | FLASH_CMD_XE | FLASH_CMD_MAS1 | FLASH_CMD_ERASE;
        DELAY_WaitUs( FLASH_DELAY_TNVS_US ); /* Tnvs >= 5 мкс */

        MDR_FLASH->CMD |= FLASH_CMD_NVSTR;
        DELAY_WaitMs( FLASH_DELAY_TERASE_MS ); /* Terase = 40 мс */

        MDR_FLASH->CMD &= ~FLASH_CMD_ERASE;
        DELAY_WaitUs( FLASH_DELAY_TNVH_US ); /* Tnvh >= 5 мкс (увеличено для Mass Erase) */
        DELAY_WaitUs( FLASH_DELAY_TNVH_US ); /* Дополнительная задержка для Mass Erase */
        MDR_FLASH->CMD &= ~( FLASH_CMD_XE | FLASH_CMD_MAS1 | FLASH_CMD_NVSTR );
        DELAY_WaitUs( FLASH_DELAY_TRCV_US ); /* Trcv >= 10 мкс */
    }

    MDR_FLASH->CMD = cmd_base;
}

/**
 * @brief   Программирование одного слова (4 байта) в Flash-память в регистровом режиме.
 * @details Реализует алгоритм записи слова согласно спецификации для CHIP_ID=217.
 *          Выполняется в несколько этапов: установка адреса и данных, затем
 *          последовательность битов управления с точными задержками.
 * @param   Addr Адрес для программирования (должен быть выровнен по 4 байта).
 * @param   Data Данные для записи (32-битное слово).
 * @note    Функция работает только в режиме программирования (CON=1).
 *          Время программирования Tprog критично для надежности записи.
 */
SECTION_PRGCODE __attribute__( ( noinline ) ) static void Flash_ProgramWord_Direct( uint32_t Addr, uint32_t Data )
{
    uint32_t cmd_base = MDR_FLASH->CMD & ( FLASH_CMD_CON | 0x38 | FLASH_CMD_TMR );

    MDR_FLASH->ADR = Addr;
    MDR_FLASH->DI = Data;

    MDR_FLASH->CMD = cmd_base | FLASH_CMD_XE | FLASH_CMD_PROG;
    DELAY_WaitUs( FLASH_DELAY_TNVS_US ); /* Tnvs >= 5 мкс */

    MDR_FLASH->CMD |= FLASH_CMD_NVSTR;
    DELAY_WaitUs( FLASH_DELAY_TPGS_US ); /* Tpgs >= 10 мкс */

    MDR_FLASH->CMD |= FLASH_CMD_YE;
    {
        static uint8_t first_prog_delay = 1;
        if ( first_prog_delay )
        {
            const uint32_t delay_const_ms = DELAY_PROGRAM_GET_CONST_MS( SystemCoreClock );
            const uint32_t delay_ticks = DELAY_GET_TICKS_US( FLASH_DELAY_TPROG_US, delay_const_ms );
            LOG_PARAM( "First prog delay ticks", delay_ticks );
            const uint64_t delay_start = ReadCycleCount();
            DELAY_WaitUs( FLASH_DELAY_TPROG_US ); /* Tprog = 40 мкс (максимум из спецификации) */
            const uint64_t delay_end = ReadCycleCount();
            const uint64_t delay_cycles = delay_end - delay_start;
            LOG_PARAM( "First prog delay cycles", ( uint32_t ) delay_cycles );
            LOG_PARAM( "First prog delay ms", CyclesToMilliseconds( delay_cycles ) );
            first_prog_delay = 0;
        }
        else
        {
            DELAY_WaitUs( FLASH_DELAY_TPROG_US );;
        }
    }

    MDR_FLASH->CMD &= ~FLASH_CMD_YE;
    DELAY_WaitUs( 1 ); /* Tadh >= 20 нс (минимальная задержка 1 мкс) */

    MDR_FLASH->CMD &= ~FLASH_CMD_PROG;
    DELAY_WaitUs( FLASH_DELAY_TNVH_US ); /* Tnvh >= 5 мкс */

    MDR_FLASH->CMD &= ~( FLASH_CMD_XE | FLASH_CMD_NVSTR );
    DELAY_WaitUs( FLASH_DELAY_TRCV_US ); /* Trcv >= 10 мкс */

    MDR_FLASH->CMD = cmd_base;
}

/**
 * @brief   Чтение одного слова (4 байта) из Flash-памяти в регистровом режиме.
 * @details Реализует алгоритм чтения слова согласно спецификации для CHIP_ID=217.
 *          Устанавливает адрес, включает усилитель считывания и считывает данные
 *          из регистра FLASH_DO после времени доступа Tacc.
 * @param   Addr Адрес для чтения (должен быть выровнен по 4 байта).
 * @return  Считанные данные (32-битное слово).
 * @note    Функция работает как в обычном, так и в режиме программирования.
 *          Время доступа Tacc <= 40 нс при комнатной температуре.
 */
SECTION_PRGCODE static uint32_t Flash_ReadWord_Direct( uint32_t Addr )
{
    uint32_t cmd_base = MDR_FLASH->CMD & ( FLASH_CMD_CON | 0x38 | FLASH_CMD_TMR );
    uint32_t data;

    MDR_FLASH->ADR = Addr;
    MDR_FLASH->CMD = cmd_base | FLASH_CMD_XE | FLASH_CMD_YE;
    __asm volatile( "nop" ); /* Txys/Tas >= 1 нс */
    MDR_FLASH->CMD = cmd_base | FLASH_CMD_XE | FLASH_CMD_YE | FLASH_CMD_SE;
    __asm volatile( "nop; nop; nop; nop; nop; nop; nop; nop" ); /* Tacc >= 40 нс */
    data = MDR_FLASH->DO;

    MDR_FLASH->CMD = cmd_base;
    return data;
}

/* ========================================================================
   API SEGGER FLASH LOADER
   ======================================================================== */

/**
 * @brief   Стирание сектора (страницы) Flash-памяти.
 * @details Обязательная функция SEGGER Flash Loader API. Выполняет стирание
 *          указанного количества секторов по 4 КБ каждый. Использует прямую
 *          работу с регистрами Flash-контроллера для обеспечения точных таймингов.
 * @param   SectorAddr  Адрес начала стираемого сектора (должен быть выровнен по 4 КБ).
 * @param   SectorIndex Индекс сектора (начиная с 0, игнорируется в реализации).
 * @param   NumSectors  Количество секторов для стирания.
 * @return  0 при успехе, 1 при ошибке (невыровненный адрес).
 * @note    Каждый сектор стирается отдельно с полными задержками Terase.
 *          Операция может занять значительное время при большом NumSectors.
 */
SECTION_PRGCODE int SEGGER_FL_Erase( uint32_t SectorAddr, uint32_t SectorIndex, uint32_t NumSectors )
{
    ( void ) SectorIndex;

    LOG_MSG( "\n--- SFL: Erase ---" );
    LOG_PARAM( "SectorAddr", SectorAddr );
    LOG_PARAM( "NumSectors", NumSectors );

    if ( SectorAddr % MEM_FLASH_PAGE_SIZE != 0 )
    {
        LOG_MSG( "  ERROR: Unaligned SectorAddr" );
        return 1;
    }
    const uint64_t erase_start_cycles = ReadCycleCount();
    LOG_REG( "MDR_FLASH->KEY (Before Erase)", MDR_FLASH->KEY );
    LOG_REG( "MDR_FLASH->CMD (Before Erase)", MDR_FLASH->CMD );

    for ( uint32_t i = 0; i < NumSectors; i++ )
    {
        Flash_ErasePage_Direct( SectorAddr + ( i * MEM_FLASH_PAGE_SIZE ) );
    }

    const uint64_t erase_end_cycles = ReadCycleCount();
    const uint64_t erase_cycles = erase_end_cycles - erase_start_cycles;
    LOG_PARAM( "Erase cycles", ( uint32_t ) erase_cycles );
    LOG_PARAM( "Total erase time ms", CyclesToMilliseconds( erase_cycles ) );
    LOG_REG( "MDR_FLASH->CMD (End)", MDR_FLASH->CMD );
    LOG_MSG( "  -> Sector Erased " );

    return 0;
}

/** @brief   Стирание всей Flash-памяти (Mass Erase).
 *           Обязательная функция.
 * @return  0 при успехе, 1 при ошибке.
 */
SECTION_PRGCODE int SEGGER_FL_EraseChip( void )
{
    LOG_MSG( "\n--- SFL: EraseChip (Mass Erase) ---" );
    LOG_REG( "MDR_FLASH->CMD (Start)", MDR_FLASH->CMD );

    Flash_EraseChip_Direct();

    LOG_REG( "MDR_FLASH->CMD (End)", MDR_FLASH->CMD );
    LOG_MSG( "  -> Chip Erase Complete" );
    return 0;
}

/**
 * @brief   Программирование данных в Flash-память.
 * @details Обязательная функция SEGGER Flash Loader API. Записывает массив байт
 *          в Flash-память, преобразуя их в 32-битные слова. Использует прямую
 *          работу с регистрами для обеспечения точных таймингов программирования.
 * @param   DestAddr Адрес для программирования (должен быть выровнен по 4 байта).
 * @param   NumBytes Количество байт для программирования (должно быть кратно 4).
 * @param   pSrcBuff Указатель на буфер с данными для записи.
 * @return  0 при успехе, 1 при ошибке (невыровненные адреса/размер).
 * @note    Каждое слово программируется отдельно с задержкой Tprog = 40 мс.
 *          Операция может быть длительной при большом объеме данных.
 */
SECTION_PRGCODE int SEGGER_FL_Program( uint32_t DestAddr, uint32_t NumBytes, uint8_t* pSrcBuff )
{
    LOG_MSG( "\n--- SFL: Program ---" );
    LOG_PARAM( "DestAddr", DestAddr );
    LOG_PARAM( "NumBytes", NumBytes );

    if ( DestAddr % MEM_FLASH_WORD_SIZE != 0 || NumBytes % MEM_FLASH_WORD_SIZE != 0 )
    {
        LOG_MSG( "  ERROR: Unaligned Access" );
        return 1;
    }

    LOG_REG( "MDR_FLASH->KEY (Before Program)", MDR_FLASH->KEY );
    LOG_REG( "MDR_FLASH->CMD (Before Program)", MDR_FLASH->CMD );

    const uint64_t program_start_cycles = ReadCycleCount();
    uint32_t programmed_words = 0;

    for ( uint32_t i = 0; i < NumBytes; i += MEM_FLASH_WORD_SIZE )
    {
        uint32_t word = ( uint32_t ) pSrcBuff[i] | ( ( uint32_t ) pSrcBuff[i + 1] << 8 ) |
                        ( ( uint32_t ) pSrcBuff[i + 2] << 16 ) | ( ( uint32_t ) pSrcBuff[i + 3] << 24 );
        if ( programmed_words < 4 )  // Логируем первые 4 программируемых слова
        {
            LOG_PARAM( "Programming word at offset", i );
            LOG_PARAM( "Data", word );
        }
        Flash_ProgramWord_Direct( DestAddr + i, word );
        programmed_words++;
    }

    const uint64_t program_end_cycles = ReadCycleCount();
    const uint64_t program_cycles = program_end_cycles - program_start_cycles;

    LOG_PARAM( "Total programmed words", programmed_words );
    LOG_PARAM( "Program cycles", ( uint32_t ) program_cycles );
    LOG_PARAM( "Program time ms", CyclesToMilliseconds( program_cycles ) );
    LOG_REG( "MDR_FLASH->CMD (End)", MDR_FLASH->CMD );
    LOG_MSG( "  -> Data Programmed " );

    return 0;
}

/** @brief   Проверка, что указанный регион Flash-памяти полностью стерт (заполнен заданным значением).
 *           Обязательная функция.
 * @param   Addr Адрес начала региона для проверки (должен быть выровнен по 4 байта).
 * @param   NumBytes Количество байт для проверки (должно быть кратно 4).
 * @param   BlankValue Значение, которое должно быть в каждом байте (обычно 0xFF).
 * @return  0 если регион полностью стерт, 1 если найдено несовпадение, < 0 при ошибке.
 */
SECTION_PRGCODE int SEGGER_FL_CheckBlank( uint32_t Addr, uint32_t NumBytes, uint8_t BlankValue )
{
    uint32_t i;
    uint32_t blankWord;
    uint32_t wordData;

    LOG_MSG( "\n--- SFL: CheckBlank ---" );
    LOG_PARAM( "Addr", Addr );
    LOG_PARAM( "NumBytes", NumBytes );

    if ( Addr % MEM_FLASH_WORD_SIZE != 0 || NumBytes % MEM_FLASH_WORD_SIZE != 0 )
    {
        LOG_MSG( "  ERROR: Unaligned Access" );
        return -1;
    }

    blankWord = ( ( uint32_t ) BlankValue << 24 ) | ( ( uint32_t ) BlankValue << 16 ) |
                ( ( uint32_t ) BlankValue << 8 ) | ( ( uint32_t ) BlankValue );

    for ( i = 0; i < NumBytes; i += MEM_FLASH_WORD_SIZE )
    {
        wordData = Flash_ReadWord_Direct( Addr + i );
        if ( wordData != blankWord )
        {
            LOG_MSG( "  ERROR: Not blank at offset" );
            LOG_PARAM( "Offset", i );
            LOG_PARAM( "Expected (blank)", blankWord );
            LOG_PARAM( "Actual", wordData );
            return 1;
        }
    }

    LOG_MSG( "  -> Region is blank" );
    return 0;
}

/**
 * @brief   Проверка данных в Flash-памяти на соответствие эталонным.
 * @details Обязательная функция SEGGER Flash Loader API. Сравнивает содержимое
 *          Flash-памяти с эталонными данными. Использует прямое чтение через
 *          регистры Flash-контроллера для обхода AHB-кэша.
 * @param   Addr     Адрес начала региона для проверки (выровнен по 4 байта).
 * @param   NumBytes Количество байт для проверки (кратно 4).
 * @param   pData    Указатель на буфер с эталонными данными.
 * @return  Адрес первого несовпадения при ошибке, или (Addr + NumBytes) при успехе.
 * @note    При обнаружении ошибки возвращает адрес несовпадающего слова.
 *          Используется J-Link для верификации после программирования.
 */
SECTION_PRGCODE uint32_t SEGGER_FL_Verify( uint32_t Addr, uint32_t NumBytes, uint8_t* pData )
{
    LOG_MSG( "\n--- SFL: Verify ---" );
    LOG_PARAM( "Addr", Addr );
    LOG_PARAM( "NumBytes", NumBytes );

    if ( Addr % MEM_FLASH_WORD_SIZE != 0 || NumBytes % MEM_FLASH_WORD_SIZE != 0 )
    {
        LOG_MSG( "  ERROR: Unaligned Access" );
        return Addr;
    }

    uint32_t verified_words = 0;
    const uint64_t verify_start_cycles = ReadCycleCount();

    for ( uint32_t i = 0; i < NumBytes; i += MEM_FLASH_WORD_SIZE )
    {
        uint32_t expected = ( ( uint32_t ) pData[i] ) | ( ( uint32_t ) pData[i + 1] << 8 ) |
                            ( ( uint32_t ) pData[i + 2] << 16 ) | ( ( uint32_t ) pData[i + 3] << 24 );

        uint32_t actual = Flash_ReadWord_Direct( Addr + i );

        if ( verified_words < 4 )  // Логируем первые 4 слова для диагностики
        {
            LOG_PARAM( "Verifying word at offset", i );
            LOG_PARAM( "Expected", expected );
            LOG_PARAM( "Actual", actual );
        }

        if ( actual != expected )
        {
            LOG_MSG( "  ERROR: Mismatch at word index " );
            LOG_PARAM( "WordIndex ", i / MEM_FLASH_WORD_SIZE );
            LOG_PARAM( "Address ", Addr + i );
            LOG_PARAM( "Expected ", expected );
            LOG_PARAM( "Actual ", actual );
            uint32_t bit_diff = expected ^ actual;
            LOG_PARAM( "Bit difference (XOR)", bit_diff );
            // Логируем предыдущие слова для контекста
            if ( i >= MEM_FLASH_WORD_SIZE )
            {
                uint32_t prev_actual = Flash_ReadWord_Direct( Addr + i - MEM_FLASH_WORD_SIZE );
                uint32_t prev_expected = ( ( uint32_t ) pData[i - 4] ) | ( ( uint32_t ) pData[i - 3] << 8 ) |
                                         ( ( uint32_t ) pData[i - 2] << 16 ) | ( ( uint32_t ) pData[i - 1] << 24 );
                LOG_PARAM( "Prev Expected", prev_expected );
                LOG_PARAM( "Prev Actual", prev_actual );
            }
            return Addr + i;
        }
        verified_words++;
    }

    const uint64_t verify_end_cycles = ReadCycleCount();
    const uint64_t verify_cycles = verify_end_cycles - verify_start_cycles;

    LOG_PARAM( "Total verified words", verified_words );
    LOG_PARAM( "Verify cycles", ( uint32_t ) verify_cycles );
    LOG_PARAM( "Verify time ms", CyclesToMilliseconds( verify_cycles ) );

    LOG_MSG( "  -> Verify OK" );
    return Addr + NumBytes;
}

/** @brief   Чтение данных из Flash-памяти в указанный буфер.
 *           Обязательная функция.
 * @param   Addr Адрес начала региона для чтения (должен быть выровнен по 4 байта).
 * @param   NumBytes Количество байт для чтения (должно быть кратно 4).
 * @param   pDestBuff Указатель на буфер для сохранения считанных данных.
 * @return  Количество считанных байт при успехе, < 0 при ошибке.
 */
SECTION_PRGCODE int SEGGER_FL_Read( uint32_t Addr, uint32_t NumBytes, uint8_t* pDestBuff )
{
    LOG_MSG( "\n--- SFL: Read ---" );
    LOG_PARAM( "Addr", Addr );
    LOG_PARAM( "NumBytes", NumBytes );

    if ( Addr % MEM_FLASH_WORD_SIZE != 0 || NumBytes % MEM_FLASH_WORD_SIZE != 0 )
    {
        LOG_MSG( "  ERROR: Unaligned Access" );
        return -1;
    }

    uint32_t WordCount = NumBytes / MEM_FLASH_WORD_SIZE;
    uint32_t* pDest32 = ( uint32_t* ) pDestBuff;

    for ( uint32_t i = 0; i < WordCount; i++ )
    {
        pDest32[i] = Flash_ReadWord_Direct( Addr + ( i * 4 ) );
    }

    LOG_MSG( "  -> Read Complete" );
    return ( int ) NumBytes;
}

/**
 * @brief   Аппаратный подсчет CRC (заглушка).
 *          Опциональная функция, здесь не используется (J-Link считает самостоятельно).
 * @param   CRC      Начальное значение CRC.
 * @param   Addr     Адрес начала.
 * @param   NumBytes Количество байт.
 * @param   Polynom  Полином для расчета.
 * @return  Значение CRC.
 */
SECTION_PRGCODE uint32_t SEGGER_FL_CalcCRC( uint32_t CRC, uint32_t Addr, uint32_t NumBytes, uint32_t Polynom )
{
    ( void ) CRC;
    ( void ) Addr;
    ( void ) NumBytes;
    ( void ) Polynom;
    return 0xFFFFFFFFUL;
}

/**
 * @brief   Функция запуска (заглушка).
 *          Опциональная функция. Используется в Turbo-режиме, здесь не применяется.
 * @param   pInfo    Указатель на структуру с параметрами старта.
 */
SECTION_PRGCODE void SEGGER_FL_Start( volatile struct SEGGER_FL_CMD_INFO* pInfo )
{
    ( void ) pInfo;
}

// -----------------------------------------------------------------------------
// Описание устройства
// -----------------------------------------------------------------------------
/**
 * @brief   Структура описания Flash-памяти для J-Link.
 * @details Располагается в секции DevDscr. J-Link использует эту структуру
 *          для получения информации о банке памяти: адреса, размеры секторов,
 *          таймауты операций. При работе с NVR банком J-Link использует ту же
 *          структуру, но адреса передаются относительно 0x00000000.
 * @warning ChunkSize=4 критично: J-Link вызывает Program() по одному слову,
 *          сбрасывая внутренний таймаут после каждого. Предотвращает ошибку
 *          "Timeout while programming sector" при больших объемах данных.
 */
SECTION_DEVDSCR const DeviceInfo FlashDevice = {
    ALGO_VERSION,           /* Версия алгоритма (0x0101) */
    "MDR1206FI Internal",   /* Имя устройства */
    ONCHIP,                 /* Тип: 1 = On-chip Flash */
    0x10000000,             /* Базовый адрес основной памяти */
    0x00080000,             /* Полный размер: 512 КБ (0x80000 * 1) */
    4,                      /* Chunk size: 4 байта (слово) */
    0,                      /* Зарезервировано */
    0xFF,                   /* Значение стертой ячейки */
    200,                    /* Таймаут на слово (мс): Tprog=40мс + запас */
    500,                    /* Таймаут стирания сектора (мс): Terase=40мс + запас */
    /* Карта секторов: все сектора по 4 КБ */
    {
        { 0x1000, 0x00000000 },    /* Сектор 0: размер 0x1000, смещение 0 */
        { 0xFFFFFFFF, 0xFFFFFFFF } /* Маркер конца таблицы секторов */
    }
};

// -----------------------------------------------------------------------------
// Таблица функций
// -----------------------------------------------------------------------------

/**
 * @brief   Таблица точек входа для J-Link.
 * @details Должна располагаться в начале секции PrgCode. Секция PrgCodeTable
 *          гарантирует это размещение в loader.ld. J-Link ищет эту таблицу
 *          для получения указателей на функции SEGGER Flash Loader API.
 *          Нулевые указатели означают нереализованные опциональные функции.
 */
__attribute__( ( section( "PrgCodeTable" ) ) ) void ( *const g_pFuncs[] )( void ) =
{
    ( void ( * )( void ) )( SEGGER_FL_Prepare ),       // 0: Init (обязательная)
    ( void ( * )( void ) )( SEGGER_FL_Restore ),       // 1: UnInit (обязательная)
    ( void ( * )( void ) )( SEGGER_FL_Erase ),         // 2: EraseSector (обязательная)
    ( void ( * )( void ) )( SEGGER_FL_Program ),       // 3: ProgramPage (обязательная)
    ( void ( * )( void ) )( SEGGER_FL_Verify ),        // 4: Verify (обязательная, обход AHB-кэша)
    ( void ( * )( void ) )( SEGGER_FL_EraseChip ),     // 5: EraseChip (обязательная, Mass Erase)
    ( void ( * )( void ) )( SEGGER_FL_CheckBlank ),    // 6: CheckBlank (обязательная, обход AHB-кэша)
    ( void ( * )( void ) )( SEGGER_FL_Read ),          // 7: Read (обязательная, через регистры)
    ( void ( * )( void ) )( 0 ),                       // 8: UnSec (опциональная, не реализована)
    ( void ( * )( void ) )( SEGGER_FL_CalcCRC ),       // 9: CalcCRC (опциональная, заглушка)
    ( void ( * )( void ) )( SEGGER_FL_Start ),         // 10: Start (опциональная, заглушка)
    ( void ( * )( void ) )( 0 ),                       // 11: GetFlashInfo (опциональная, не реализована)
};
