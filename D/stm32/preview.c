#include "boost.h"
#include "boost_params.h"
#include "stm32g4xx.h"

enum {
    PWM_COUNTS = PWM_ARR + 1u,
    CONTROL_STRIDE = PWM_FSW_HZ / CTRL_FREQ_HZ,
    ADC_FRAME_TIMEOUT = PWM_COUNTS + PWM_COUNTS / 2u,
    UART_BAUD = 115200u
};

_Static_assert(PWM_TIM_CLK_HZ == 170000000u, "Clock profile needs 170 MHz timer clock");
_Static_assert(PWM_TIM_CLK_HZ == PWM_FSW_HZ * PWM_COUNTS, "PWM frequency mismatch");
_Static_assert(PWM_FSW_HZ % CTRL_FREQ_HZ == 0 && CONTROL_STRIDE == TIM1_RCR + 1u,
               "Control updates require a whole-number ADC frame stride");
_Static_assert(PWM_COUNTS > 1440u, "ADC preview sequence must fit before the next period");

static Boost controller;
static volatile BoostCommand pending_command;
static BoostFrame latest_frame;
static uint32_t last_frame_cycles;
static uint32_t frame_count;
static uint32_t longest_step_cycles;
static uint32_t frames_in_tick;

/* ST's general-purpose startup calls this hook. This image is freestanding C. */
void __libc_init_array(void)
{
}

static bool wait_bits(volatile const uint32_t *reg, uint32_t mask, uint32_t expected)
{
    for (uint32_t tries = 0; tries < 2000000u; ++tries) {
        if ((*reg & mask) == expected) {
            return true;
        }
    }
    return false;
}

static bool configure_clock(void)
{
    RCC->APB1ENR1 |= RCC_APB1ENR1_PWREN;
    (void)RCC->APB1ENR1;
    PWR->CR1 = (PWR->CR1 & ~PWR_CR1_VOS) | PWR_CR1_VOS_0;
    if (!wait_bits(&PWR->SR2, PWR_SR2_VOSF, 0)) {
        return false;
    }
    PWR->CR5 &= ~PWR_CR5_R1MODE;
    if (!wait_bits(&PWR->SR2, PWR_SR2_VOSF, 0)) {
        return false;
    }
    FLASH->ACR = (FLASH->ACR & ~FLASH_ACR_LATENCY) | FLASH_ACR_LATENCY_4WS;
    if (!wait_bits(&FLASH->ACR, FLASH_ACR_LATENCY, FLASH_ACR_LATENCY_4WS)) {
        return false;
    }
    /* HSI16 / 4 * 85 / 2. Slow AHB temporarily during the boost transition. */
    RCC->PLLCFGR = RCC_PLLCFGR_PLLSRC_HSI | (3u << RCC_PLLCFGR_PLLM_Pos)
        | (85u << RCC_PLLCFGR_PLLN_Pos) | RCC_PLLCFGR_PLLREN;
    RCC->CR |= RCC_CR_PLLON;
    if (!wait_bits(&RCC->CR, RCC_CR_PLLRDY, RCC_CR_PLLRDY)) {
        return false;
    }
    RCC->CFGR = RCC_CFGR_HPRE_DIV2 | RCC_CFGR_SW_PLL;
    if (!wait_bits(&RCC->CFGR, RCC_CFGR_SWS, RCC_CFGR_SWS_PLL)) {
        return false;
    }
    for (unsigned i = 0; i < 32u; ++i) {
        __NOP();
    }
    RCC->CFGR &= ~RCC_CFGR_HPRE;
    SystemCoreClockUpdate();
    return SystemCoreClock == PWM_TIM_CLK_HZ;
}

static void configure_uart(void)
{
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOAEN;
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    (void)RCC->AHB2ENR;
    (void)RCC->APB2ENR;
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~0xff0u) | (7u << 4) | (7u << 8);
    GPIOA->MODER = (GPIOA->MODER & ~(GPIO_MODER_MODE9 | GPIO_MODER_MODE10))
        | GPIO_MODER_MODE9_1 | GPIO_MODER_MODE10_1;
    USART1->BRR = (PWM_TIM_CLK_HZ + UART_BAUD / 2u) / UART_BAUD;
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void configure_timer(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
    (void)RCC->APB2ENR;
    TIM1->CR1 = TIM_CR1_ARPE;
    TIM1->ARR = PWM_ARR;
    TIM1->RCR = 0;
    TIM1->CCMR1 = (6u << TIM_CCMR1_OC1M_Pos) | TIM_CCMR1_OC1PE;
    TIM1->CCMR2 = (7u << TIM_CCMR2_OC4M_Pos) | TIM_CCMR2_OC4PE;
    TIM1->CCR1 = 0;
    /* Three injected samples take about 4.24 us. Start a quiet-window capture
     * one quarter into the 10 us period with the gate physically disconnected.
     */
    TIM1->CCR4 = PWM_COUNTS / 4u;
    TIM1->CR2 = 7u << TIM_CR2_MMS2_Pos;  /* OC4REF -> TRGO2 */
    TIM1->CCER = 0;
    TIM1->BDTR = 0;                       /* MOE and AOE stay clear. PA8 has no AF. */
    TIM1->EGR = TIM_EGR_UG;
}

static bool configure_adc(void)
{
    GPIOA->MODER |= GPIO_MODER_MODE0 | GPIO_MODER_MODE1 | GPIO_MODER_MODE2;
    RCC->AHB2ENR |= RCC_AHB2ENR_ADC12EN;
    (void)RCC->AHB2ENR;
    ADC12_COMMON->CCR = ADC_CCR_CKMODE_0 | ADC_CCR_CKMODE_1;
    ADC1->CR &= ~ADC_CR_DEEPPWD;
    ADC1->CR |= ADC_CR_ADVREGEN;
    const uint32_t started = DWT->CYCCNT;
    while (DWT->CYCCNT - started < PWM_TIM_CLK_HZ / 10000u) {
        __NOP();
    }
    ADC1->CR |= ADC_CR_ADCAL;
    if (!wait_bits(&ADC1->CR, ADC_CR_ADCAL, 0)) {
        return false;
    }
    ADC1->CFGR = ADC_CFGR_JQDIS;
    ADC1->SMPR1 = (4u << ADC_SMPR1_SMP1_Pos) | (4u << ADC_SMPR1_SMP2_Pos)
        | (4u << ADC_SMPR1_SMP3_Pos);
    ADC1->JSQR = (2u << ADC_JSQR_JL_Pos) | ADC_JSQR_JEXTSEL_3 | ADC_JSQR_JEXTEN_0
        | (1u << ADC_JSQR_JSQ1_Pos) | (2u << ADC_JSQR_JSQ2_Pos) | (3u << ADC_JSQR_JSQ3_Pos);
    ADC1->ISR = ADC_ISR_ADRDY;
    ADC1->CR |= ADC_CR_ADEN;
    if (!wait_bits(&ADC1->ISR, ADC_ISR_ADRDY, ADC_ISR_ADRDY)) {
        return false;
    }
    ADC1->ISR = ADC_ISR_JEOS | ADC_ISR_JEOC | ADC_ISR_JQOVF;
    ADC1->IER = ADC_IER_JEOSIE | ADC_IER_JQOVFIE;
    NVIC_SetPriority(ADC1_2_IRQn, 1);
    NVIC_EnableIRQ(ADC1_2_IRQn);
    ADC1->CR |= ADC_CR_JADSTART;
    return true;
}

void ADC1_2_IRQHandler(void)
{
    const uint32_t entered = DWT->CYCCNT;
    const uint32_t flags = ADC1->ISR;
    latest_frame = (BoostFrame){
        .vin = (uint16_t)ADC1->JDR3, .vout = (uint16_t)ADC1->JDR1, .iout = (uint16_t)ADC1->JDR2
    };
    ADC1->ISR = flags & (ADC_ISR_JEOS | ADC_ISR_JEOC | ADC_ISR_JQOVF);
    const uint32_t age = entered - last_frame_cycles;
    last_frame_cycles = entered;
    const bool missed = age > ADC_FRAME_TIMEOUT;
    ++frame_count;
    if (missed || (flags & (ADC_ISR_JEOS | ADC_ISR_JQOVF)) != ADC_ISR_JEOS
        || latest_frame.vin >= ADC_FULL_SCALE || latest_frame.vout >= ADC_FULL_SCALE
        || latest_frame.iout >= ADC_FULL_SCALE) {
        boost_trip(&controller, BOOST_ADC_INVALID);
        frames_in_tick = 0;
        pending_command = BOOST_NONE;
        return;
    }
    if (++frames_in_tick == CONTROL_STRIDE) {
        frames_in_tick = 0;
        const BoostCommand command = pending_command;
        pending_command = BOOST_NONE;
        /* This preview has no validated board, independent hardware break or drive output. */
        boost_step(&controller, &latest_frame, command, 0, false, false);
    }
    const uint32_t cost = DWT->CYCCNT - entered;
    if (cost > longest_step_cycles) {
        longest_step_cycles = cost;
    }
}

void SysTick_Handler(void)
{
    if (DWT->CYCCNT - last_frame_cycles > ADC_FRAME_TIMEOUT) {
        boost_trip(&controller, BOOST_ADC_INVALID);
    }
}

static void uart_char(char ch)
{
    if (wait_bits(&USART1->ISR, USART_ISR_TXE, USART_ISR_TXE)) {
        USART1->TDR = (uint8_t)ch;
    }
}

static void uart_text(const char *text)
{
    while (*text) {
        uart_char(*text++);
    }
}

static void uart_number(uint32_t number)
{
    char digits[10];
    unsigned count = 0;
    do {
        digits[count++] = (char)('0' + number % 10u);
        number /= 10u;
    } while (number);
    while (count > 0) {
        uart_char(digits[--count]);
    }
}

static void uart_status(void)
{
    __disable_irq();
    const BoostFrame frame = latest_frame;
    const BoostState state = controller.state;
    const BoostFault fault = controller.fault;
    const uint32_t count = frame_count;
    const uint32_t cycles = longest_step_cycles;
    __enable_irq();
    uart_text("D preview power_ready=0 state="); uart_number(state);
    uart_text(" fault="); uart_number(fault);
    uart_text(" vin_adc="); uart_number(frame.vin);
    uart_text(" vout_adc="); uart_number(frame.vout);
    uart_text(" iout_adc="); uart_number(frame.iout);
    uart_text(" frames="); uart_number(count);
    uart_text(" max_adc_handler_cycles="); uart_number(cycles);
    uart_text("\r\n");
}

int main(void)
{
    boost_init(&controller, &boost_nominal_calibration);
    if (!configure_clock()) {
        for (;;) {
            __WFI();
        }
    }
    configure_uart();
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    configure_timer();
    if (configure_adc()) {
        last_frame_cycles = DWT->CYCCNT;
        /* Equal priority ensures the watchdog and ADC cannot preempt each other's state updates. */
        SysTick_Config(PWM_TIM_CLK_HZ / 20000u);
        NVIC_SetPriority(SysTick_IRQn, 1);
        TIM1->CR1 |= TIM_CR1_CEN;
    } else {
        boost_trip(&controller, BOOST_ADC_INVALID);
    }
    uart_status();
    for (;;) {
        if (USART1->ISR & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE)) {
            (void)USART1->RDR;
            USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF;
        }
        if (USART1->ISR & USART_ISR_RXNE) {
            const uint32_t ch = USART1->RDR;
            if (ch == 'r') {
                pending_command = BOOST_RESET;
            }
            if (ch == '?' || ch == 'e' || ch == 's' || ch == 'r') {
                uart_status();
            }
        }
    }
}
