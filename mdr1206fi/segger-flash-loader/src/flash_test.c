/**
 * @file    flash_test.c
 * @brief   Тест функций Flash-памяти MDR1206FI для SEGGER Flash Loader.
 *          Запускается из RAM (RAM_TCM_debug конфигурация).
 *
 * Покрываемые функции SPL и загрузчика:
 *   - FLASH_GetChipID()
 *   - FLASH_SetRegistersLock() / FLASH_GetRegistersLock()
 *   - FLASH_ErasePage()
 *   - FLASH_EraseAllPages() — Mass Erase (опционально, см. RUN_MASS_ERASE_TEST)
 *   - FLASH_ProgramWord()   / FLASH_ReadWord()
 *   - FLASH_ProgramWordBurst() / FLASH_ReadWordBurst()
 *   - SEGGER_FL_Prepare()
 *   - SEGGER_FL_Erase()
 *   - SEGGER_FL_Program()
 *   - SEGGER_FL_Read()
 *   - SEGGER_FL_CheckBlank()
 *   - SEGGER_FL_Restore()
 *
 * ВАЖНО: FLASH_ReadWord() и FLASH_ReadWordBurst() работают через регистры
 * Flash-контроллера (CMD, ADR, DO) — они требуют РАЗБЛОКИРОВАННОГО доступа,
 * точно так же как операции записи и стирания.
 * Если вызвать их после FLASH_SetRegistersLock(SET), запись в CMD игнорируется,
 * и функция вернёт stale-данные из регистра DO.
 * Правило: FLASH_SetRegistersLock(SET) — только ПОСЛЕ всех операций чтения и записи.
 */

#include <stdint.h>
#include <stddef.h>

#include "MDR32VF0xI_config.h"
#include "MDR32VF0xI_flash.h"
#include "MDR32VF0xI_utils.h"
#include "system_MDR32VF0xI.h"
#include "SEGGER_RTT.h"

#include "flash_test.h"

/* ==========================================================================
   Настройка теста
   ========================================================================== */

/** Раскомментировать, чтобы включить тест полного стирания Flash (512 КБ).
 *  ВНИМАНИЕ: уничтожает всё содержимое основного банка! */
#define RUN_MASS_ERASE_TEST

/** Ожидаемый Chip ID для MDR1206FI */
#define EXPECTED_CHIP_ID   ( 217u )

/**
 *  Тестируем последние 2 страницы основного банка:
 *    MDR1206FI main Flash: 0x10000000 – 0x1007FFFF (512 КБ, 128 страниц по 4 КБ)
 *    Страница 126: 0x1007E000
 *    Страница 127: 0x1007F000
 */
#define FLASH_MAIN_BASE         ( 0x10000000UL )
#define FLASH_PAGE_SIZE         ( 0x1000UL )           /* 4 КБ */
#define FLASH_WORD_SIZE         ( 4UL )
#define FLASH_WORDS_PER_PAGE    ( FLASH_PAGE_SIZE / FLASH_WORD_SIZE )   /* 1024 слова */

#define TEST_PAGE_A_NUM         ( 126u )
#define TEST_PAGE_B_NUM         ( 127u )
#define TEST_PAGE_A_ADDR        ( FLASH_MAIN_BASE + TEST_PAGE_A_NUM * FLASH_PAGE_SIZE )
#define TEST_PAGE_B_ADDR        ( FLASH_MAIN_BASE + TEST_PAGE_B_NUM * FLASH_PAGE_SIZE )

/** Размер буфера для пакетных операций и тестов API загрузчика (кратен 4). */
#define BURST_WORDS             ( 32u )
#define API_BUF_BYTES           ( 64u )     /* 16 слов */

/* ==========================================================================
   Прототипы SEGGER Flash Loader API (определены в loader.c)
   ========================================================================== */
struct SEGGER_FL_CMD_INFO;
int      SEGGER_FL_Prepare    ( uint32_t P0, uint32_t P1, uint32_t P2 );
int      SEGGER_FL_Restore    ( uint32_t P0, uint32_t P1, uint32_t P2 );
int      SEGGER_FL_Erase      ( uint32_t SectorAddr, uint32_t SectorIndex, uint32_t NumSectors );
int      SEGGER_FL_Program    ( uint32_t DestAddr, uint32_t NumBytes, uint8_t * pSrcBuff );
int      SEGGER_FL_Read       ( uint32_t Addr, uint32_t NumBytes, uint8_t * pDestBuff );
int      SEGGER_FL_CheckBlank ( uint32_t Addr, uint32_t NumBytes, uint8_t BlankValue );

/* ==========================================================================
   Вспомогательные макросы вывода
   ========================================================================== */
#define LOG( fmt, ... )     SEGGER_RTT_printf( 0, fmt, ##__VA_ARGS__ ); DELAY_WaitMs( 1 )
#define LOG_LN( s )         LOG( s "\n" )

/* ==========================================================================
   Счётчики и инфраструктура тестов
   ========================================================================== */
static uint32_t s_passed;
static uint32_t s_failed;

static void _check( int condition, const char * name )
{
    if ( condition )
    {
        s_passed++;
        LOG( "  [PASS] %s\n", name );
    }
    else
    {
        s_failed++;
        LOG( "  [FAIL] %s\n", name );
    }
}

#define CHECK( cond, name ) _check( (int)( cond ), name )

/* ==========================================================================
   Вспомогательная функция: убедиться, что вся страница стёрта (0xFFFFFFFF).
   ВНИМАНИЕ: вызывать только при РАЗБЛОКИРОВАННЫХ регистрах Flash.
   ========================================================================== */
static int _page_is_blank( uint32_t page_addr )
{
    static uint32_t buf[ FLASH_WORDS_PER_PAGE ];
    uint32_t i;

    FLASH_ReadWordBurst( page_addr, buf, FLASH_WORDS_PER_PAGE, FLASH_BANK_MAIN );

    for ( i = 0; i < FLASH_WORDS_PER_PAGE; i++ )
    {
        if ( buf[ i ] != 0xFFFFFFFFUL )
        {
            LOG( "    blank check fail @ offset 0x%03X: 0x%08X\n",
                 (unsigned)( i * 4 ), (unsigned)buf[ i ] );
            return 0;
        }
    }
    return 1;
}

/* ==========================================================================
   ТЕСТ 0: Санитарная проверка перед запуском Flash-операций
   ========================================================================== */
static void test_sanity( void )
{
    LOG_LN( "\n[TEST 0] Sanity checks" );

    uint8_t chip_id = FLASH_GetChipID();
    LOG( "  Chip ID = %u (expected %u)\n",
         (unsigned)chip_id, (unsigned)EXPECTED_CHIP_ID );
    CHECK( chip_id == EXPECTED_CHIP_ID, "Chip ID == 217 (MDR1206FI)" );

    LOG( "  SystemCoreClock = %u Hz\n", (unsigned)SystemCoreClock );
    CHECK( SystemCoreClock >= 8000000UL, "SystemCoreClock >= 8 MHz (Flash timing OK)" );
}

/* ==========================================================================
   ТЕСТ 1: Блокировка / разблокировка регистров Flash
   ========================================================================== */
static void test_lock_unlock( void )
{
    LOG_LN( "\n[TEST 1] FLASH_SetRegistersLock / FLASH_GetRegistersLock" );

    /* На входе теста SEGGER_FL_Restore уже вызван → регистры заблокированы */
    FlagStatus st = FLASH_GetRegistersLock();
    CHECK( st == SET, "Registers locked on entry (after SEGGER_FL_Restore)" );

    FLASH_SetRegistersLock( RESET );
    st = FLASH_GetRegistersLock();
    CHECK( st == RESET, "Registers unlocked after SetRegistersLock(RESET)" );

    FLASH_SetRegistersLock( SET );
    st = FLASH_GetRegistersLock();
    CHECK( st == SET, "Registers locked after SetRegistersLock(SET)" );

    /* Выходим с заблокированными регистрами; следующие тесты сами разблокируют. */
}

/* ==========================================================================
   ТЕСТ 2: Стирание страницы и проверка на пустоту
   ========================================================================== */
static void test_erase_page( void )
{
    LOG( "\n[TEST 2] FLASH_ErasePage @ page %u (0x%08X)\n",
         TEST_PAGE_A_NUM, (unsigned)TEST_PAGE_A_ADDR );

    FLASH_SetRegistersLock( RESET );

    FLASH_ErasePage( TEST_PAGE_A_ADDR, FLASH_BANK_MAIN );

    /* Читаем ДО блокировки: FLASH_ReadWordBurst() требует разблокированных регистров */
    CHECK( _page_is_blank( TEST_PAGE_A_ADDR ),
           "Page A is fully blank (0xFF) after ErasePage" );

    FLASH_SetRegistersLock( SET );
}

/* ==========================================================================
   ТЕСТ 3: Запись / чтение одиночных слов (FLASH_ProgramWord / FLASH_ReadWord)
   ========================================================================== */
static void test_program_word( void )
{
    LOG_LN( "\n[TEST 3] FLASH_ProgramWord / FLASH_ReadWord" );

    static const uint32_t wr[ 5 ] = {
        0x12345678UL,
        0xDEADBEEFUL,
        0xA5A5A5A5UL,
        0x00000001UL,
        0xFFFFFFFEUL,   /* однобитная запись — один бит в 0 */
    };

    FLASH_SetRegistersLock( RESET );

    FLASH_ErasePage( TEST_PAGE_A_ADDR, FLASH_BANK_MAIN );

    uint32_t i;
    for ( i = 0; i < 5; i++ )
    {
        FLASH_ProgramWord( TEST_PAGE_A_ADDR + i * FLASH_WORD_SIZE, wr[ i ], FLASH_BANK_MAIN );
    }

    /* Все чтения — до блокировки */
    int ok = 1;
    for ( i = 0; i < 5; i++ )
    {
        uint32_t rd = FLASH_ReadWord( TEST_PAGE_A_ADDR + i * FLASH_WORD_SIZE, FLASH_BANK_MAIN );
        if ( rd != wr[ i ] )
        {
            LOG( "    [%u] wrote=0x%08X read=0x%08X\n",
                 (unsigned)i, (unsigned)wr[ i ], (unsigned)rd );
            ok = 0;
        }
    }
    CHECK( ok, "ProgramWord / ReadWord: 5 words match" );

    static uint32_t tail_buf[ FLASH_WORDS_PER_PAGE - 5 ];
    FLASH_ReadWordBurst( TEST_PAGE_A_ADDR + 5 * FLASH_WORD_SIZE,
                         tail_buf, FLASH_WORDS_PER_PAGE - 5, FLASH_BANK_MAIN );
    int tail_ok = 1;
    for ( i = 0; i < FLASH_WORDS_PER_PAGE - 5; i++ )
    {
        if ( tail_buf[ i ] != 0xFFFFFFFFUL ) { tail_ok = 0; break; }
    }
    CHECK( tail_ok, "Tail of page A remains 0xFF (no side-effects)" );

    FLASH_SetRegistersLock( SET );
}

/* ==========================================================================
   ТЕСТ 4: Пакетная запись / чтение (FLASH_ProgramWordBurst / FLASH_ReadWordBurst)
   ========================================================================== */
static void test_program_burst( void )
{
    LOG( "\n[TEST 4] FLASH_ProgramWordBurst / FLASH_ReadWordBurst (%u words)\n",
         BURST_WORDS );

    static uint32_t wr_buf[ BURST_WORDS ];
    static uint32_t rd_buf[ BURST_WORDS ];
    uint32_t i;

    for ( i = 0; i < BURST_WORDS; i++ )
    {
        wr_buf[ i ] = ( i % 2 == 0 ) ? ( 0xAA000000UL | i ) : ( 0x55000000UL | i );
    }

    FLASH_SetRegistersLock( RESET );

    FLASH_ErasePage( TEST_PAGE_B_ADDR, FLASH_BANK_MAIN );
    FLASH_ProgramWordBurst( TEST_PAGE_B_ADDR, wr_buf, BURST_WORDS, FLASH_BANK_MAIN );

    /* Все чтения — до блокировки */
    FLASH_ReadWordBurst( TEST_PAGE_B_ADDR, rd_buf, BURST_WORDS, FLASH_BANK_MAIN );

    int ok = 1;
    for ( i = 0; i < BURST_WORDS; i++ )
    {
        if ( rd_buf[ i ] != wr_buf[ i ] )
        {
            LOG( "    [%02u] wrote=0x%08X read=0x%08X\n",
                 (unsigned)i, (unsigned)wr_buf[ i ], (unsigned)rd_buf[ i ] );
            ok = 0;
        }
    }
    CHECK( ok, "ProgramWordBurst / ReadWordBurst: all words match" );

    static uint32_t tail_buf[ FLASH_WORDS_PER_PAGE - BURST_WORDS ];
    FLASH_ReadWordBurst( TEST_PAGE_B_ADDR + BURST_WORDS * FLASH_WORD_SIZE,
                         tail_buf, FLASH_WORDS_PER_PAGE - BURST_WORDS, FLASH_BANK_MAIN );
    int tail_ok = 1;
    for ( i = 0; i < FLASH_WORDS_PER_PAGE - BURST_WORDS; i++ )
    {
        if ( tail_buf[ i ] != 0xFFFFFFFFUL ) { tail_ok = 0; break; }
    }
    CHECK( tail_ok, "Tail of page B remains 0xFF after burst write" );

    FLASH_SetRegistersLock( SET );
}

/* ==========================================================================
   ТЕСТ 5 (опциональный): Mass Erase — FLASH_EraseAllPages
   ========================================================================== */
#ifdef RUN_MASS_ERASE_TEST
static void test_mass_erase( void )
{
    LOG_LN( "\n[TEST 5] FLASH_EraseAllPages (Mass Erase, FLASH_BANK_MAIN)" );
    LOG_LN( "  WARNING: erasing entire 512 KB main Flash bank!" );

    FLASH_SetRegistersLock( RESET );

    /* Записываем маркеры */
    FLASH_ErasePage( TEST_PAGE_A_ADDR, FLASH_BANK_MAIN );
    FLASH_ErasePage( TEST_PAGE_B_ADDR, FLASH_BANK_MAIN );
    FLASH_ProgramWord( TEST_PAGE_A_ADDR, 0xCAFEBABEUL, FLASH_BANK_MAIN );
    FLASH_ProgramWord( TEST_PAGE_B_ADDR, 0xCAFEBABEUL, FLASH_BANK_MAIN );

    /* Верифицируем маркеры до стирания — регистры разблокированы */
    uint32_t before_a = FLASH_ReadWord( TEST_PAGE_A_ADDR, FLASH_BANK_MAIN );
    uint32_t before_b = FLASH_ReadWord( TEST_PAGE_B_ADDR, FLASH_BANK_MAIN );
    CHECK( before_a == 0xCAFEBABEUL, "Marker present in page A before mass erase" );
    CHECK( before_b == 0xCAFEBABEUL, "Marker present in page B before mass erase" );

    FLASH_EraseAllPages( FLASH_BANK_MAIN );

    /* Верифицируем результат — до блокировки */
    CHECK( _page_is_blank( TEST_PAGE_A_ADDR ), "Page A blank after mass erase" );
    CHECK( _page_is_blank( TEST_PAGE_B_ADDR ), "Page B blank after mass erase" );

    uint32_t first_word = FLASH_ReadWord( FLASH_MAIN_BASE, FLASH_BANK_MAIN );
    CHECK( first_word == 0xFFFFFFFFUL, "First word of Flash bank == 0xFF after mass erase" );

    FLASH_SetRegistersLock( SET );
}
#endif /* RUN_MASS_ERASE_TEST */

/* ==========================================================================
   ТЕСТ 6: SEGGER Flash Loader API (SEGGER_FL_*)
   ========================================================================== */
static void test_segger_fl_api( void )
{
    LOG_LN( "\n[TEST 6] SEGGER_FL_* API end-to-end" );

    static uint8_t src[ API_BUF_BYTES ];
    static uint8_t dst[ API_BUF_BYTES ];
    uint32_t i;
    int ret;

    ret = SEGGER_FL_Prepare( 0, 0, 0 );
    CHECK( ret == 0, "SEGGER_FL_Prepare returns 0" );

    ret = SEGGER_FL_Erase( TEST_PAGE_A_ADDR, 0, 1 );
    CHECK( ret == 0, "SEGGER_FL_Erase returns 0" );

    ret = SEGGER_FL_CheckBlank( TEST_PAGE_A_ADDR, FLASH_PAGE_SIZE, 0xFF );
    CHECK( ret == 0, "SEGGER_FL_CheckBlank returns 0 (stub)" );

    ret = SEGGER_FL_Read( TEST_PAGE_A_ADDR, API_BUF_BYTES, dst );
    CHECK( ret == 0, "SEGGER_FL_Read after erase returns 0" );

    int all_ff = 1;
    for ( i = 0; i < API_BUF_BYTES; i++ )
    {
        if ( dst[ i ] != 0xFF ) { all_ff = 0; break; }
    }
    CHECK( all_ff, "SEGGER_FL_Read: all bytes 0xFF after erase" );

    for ( i = 0; i < API_BUF_BYTES; i++ )
    {
        src[ i ] = ( uint8_t )( ( i % 2 == 0 ) ? 0x5A : 0xA5 );
    }

    ret = SEGGER_FL_Program( TEST_PAGE_A_ADDR, API_BUF_BYTES, src );
    CHECK( ret == 0, "SEGGER_FL_Program returns 0" );

    for ( i = 0; i < API_BUF_BYTES; i++ ) dst[ i ] = 0;
    ret = SEGGER_FL_Read( TEST_PAGE_A_ADDR, API_BUF_BYTES, dst );
    CHECK( ret == 0, "SEGGER_FL_Read after program returns 0" );

    int data_ok = 1;
    for ( i = 0; i < API_BUF_BYTES; i++ )
    {
        if ( dst[ i ] != src[ i ] )
        {
            LOG( "    [%02u] wrote=0x%02X read=0x%02X\n",
                 (unsigned)i, (unsigned)src[ i ], (unsigned)dst[ i ] );
            data_ok = 0;
        }
    }
    CHECK( data_ok, "SEGGER_FL_Program / SEGGER_FL_Read: data match" );

    ret = SEGGER_FL_Erase( TEST_PAGE_A_ADDR, 0, 1 );
    CHECK( ret == 0, "SEGGER_FL_Erase (second time) returns 0" );

    for ( i = 0; i < API_BUF_BYTES; i++ ) src[ i ] = ( uint8_t )( 0xFF ^ i );
    ret = SEGGER_FL_Program( TEST_PAGE_A_ADDR, API_BUF_BYTES, src );
    CHECK( ret == 0, "SEGGER_FL_Program (second pattern) returns 0" );

    for ( i = 0; i < API_BUF_BYTES; i++ ) dst[ i ] = 0;
    SEGGER_FL_Read( TEST_PAGE_A_ADDR, API_BUF_BYTES, dst );
    data_ok = 1;
    for ( i = 0; i < API_BUF_BYTES; i++ )
    {
        if ( dst[ i ] != src[ i ] ) { data_ok = 0; break; }
    }
    CHECK( data_ok, "SEGGER_FL_Program (second pattern) / SEGGER_FL_Read: match" );

    ret = SEGGER_FL_Program( TEST_PAGE_A_ADDR + 1, 4, src );
    CHECK( ret == -1, "SEGGER_FL_Program: non-aligned address returns -1" );

    ret = SEGGER_FL_Read( TEST_PAGE_A_ADDR, 3, dst );
    CHECK( ret == -1, "SEGGER_FL_Read: non-aligned size returns -1" );

    ret = SEGGER_FL_Restore( 0, 0, 0 );
    CHECK( ret == 0, "SEGGER_FL_Restore returns 0" );

    FlagStatus locked = FLASH_GetRegistersLock();
    CHECK( locked == SET, "Flash registers locked after SEGGER_FL_Restore" );
}

/* ==========================================================================
   Точка входа
   ========================================================================== */
void FlashTest_Run( void )
{
    s_passed = 0;
    s_failed = 0;

    LOG_LN( "" );
    LOG_LN( "==========================================" );
    LOG_LN( "  MDR1206FI Flash Self-Test" );
    LOG_LN( "==========================================" );
    LOG( "  Test page A (#%u): 0x%08X\n", TEST_PAGE_A_NUM, (unsigned)TEST_PAGE_A_ADDR );
    LOG( "  Test page B (#%u): 0x%08X\n", TEST_PAGE_B_NUM, (unsigned)TEST_PAGE_B_ADDR );

    SystemCoreClockUpdate();
    LOG( "  SystemCoreClock: %u MHz\n", (unsigned)( SystemCoreClock / 1000000u ) );

    /* SEGGER_FL_Prepare: SystemInit + Clock + Flash clock enable + DELAY_Init + Unlock */
    SEGGER_FL_Prepare( 0, 0, 0 );

    /* Закрываем, чтобы TEST 1 начался с корректного заблокированного состояния */
    SEGGER_FL_Restore( 0, 0, 0 );

    test_sanity();
    test_lock_unlock();
    test_erase_page();
    test_program_word();
    test_program_burst();

#ifdef RUN_MASS_ERASE_TEST
    test_mass_erase();
#endif

    test_segger_fl_api();

    LOG_LN( "" );
    LOG_LN( "==========================================" );
    LOG( "  Passed: %u\n", (unsigned)s_passed );
    LOG( "  Failed: %u\n", (unsigned)s_failed );
    LOG_LN( "==========================================" );
    LOG_LN( ( s_failed == 0 ) ? "  >>> ALL TESTS PASSED <<<\n"
                               : "  >>> SOME TESTS FAILED <<<\n" );
}
