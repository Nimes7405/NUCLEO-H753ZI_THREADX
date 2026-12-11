#ifndef TX_USER_H
#define TX_USER_H

/* ThreadX is the only owner of SysTick; the HAL time base runs on TIM6
   instead (see stm32h7xx_hal_timebase_tim.c). */
#define TX_TIMER_TICKS_PER_SECOND   100
#define TX_MAX_PRIORITIES           32

/* Faults are worth more than a few extra bytes: keep the names in the image
   so a crash can be attributed from the map file. */
#define TX_ENABLE_STACK_CHECKING
#define TX_DISABLE_PREEMPTION_THRESHOLD

#endif
