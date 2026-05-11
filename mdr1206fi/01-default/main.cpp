#include "MDR32VF0xI_config.h"
#include "MDR32VF0xI_rst_clk.h"
#include "MDR32VF0xI_utils.h"
#include "MDR32VF0xI_port.h"

#define LED_PORT     MDR_PORTD
#define LED_PORT_CLK RST_CLK_PCLK_PORTD
#define LED_PIN_1    PORT_PIN_15
#define LED_PINS     ( LED_PIN_1 )

void ClockConfig();
void LedConfig();

/// Время в миллисекундах между переключениями светодиода.
uint32_t ToggleTimeMs = 500;

/**
 * @brief  Настраивает тактирование.
 *
 */
void ClockConfig()
{
#if defined(USE_MDR1206FI) || defined(USE_MDR1206AFI) || defined(USE_MDR1206)
    RST_CLK_HCLK_ClkSelection(RST_CLK_CPU_HCLK_CLK_SRC_HSI);
#endif
    SystemCoreClockUpdate();
}


/**
 * @brief  Настраивает светодиоды.
 * @param  None.
 * @return None.
 */
void LedConfig()
{
    static const PORT_InitTypeDef LedPins =
    {
        .PORT_Pin       = LED_PINS,
        .PORT_Mode      = PORT_MODE_DIGITAL,
        .PORT_Direction = PORT_DIRECTION_OUTPUT,
        .PORT_Function  = PORT_FUNCTION_PORT,
        .PORT_Power     = PORT_POWER_NOMINAL_UPTO_2mA,
        .PORT_PullUp = PORT_PULL_UP_OFF,
        .PORT_PullDown = PORT_PULL_DOWN_OFF,
    };

    // Включаем тактирование порта и настраиваем пины.
    RST_CLK_PCLKCmd( LED_PORT_CLK, ENABLE );
    PORT_Init( LED_PORT, &LedPins );
}

/**
 * @brief  Точка входа.
 *
 */
int main( void )
{
    // Настраиваем тактирование и порты.
    ClockConfig();

    LedConfig();

    // Инициализируем модуль задержек, выбрав режим на основе счетчика циклов RISC-V.
    DELAY_Init( DELAY_MODE_CYCLE_COUNTER );

    while ( 1 )
    {
        // Ждем, пока не пройдет нужное количество миллисекунд, и переключаем состояние светодиода.
        DELAY_WaitMs( ToggleTimeMs );

        PORT_ToggleBit( LED_PORT, LED_PINS );
    }
}
