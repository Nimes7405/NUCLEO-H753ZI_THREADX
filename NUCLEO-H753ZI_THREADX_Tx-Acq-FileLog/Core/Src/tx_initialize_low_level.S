/**************************************************************************/
/*  Cortex-M7 GNU port of _tx_initialize_low_level for STM32H753.          */
/*                                                                        */
/*  Derived from the Azure RTOS Cortex-M33 template that ships with       */
/*  STM32Cube (threadx 6.1), adapted for Cortex-M7:                       */
/*    - SYSTEM_CLOCK is 400 MHz on this clock tree                        */
/*    - the double-precision FPU must be enabled explicitly, nothing in   */
/*      SystemInit or HAL_Init does it on the H7                          */
/*    - no CMSE / TrustZone, so no secure-state juggling                  */
/**************************************************************************/

#if (defined(__GNUC__) && !defined(__ARMCC_VERSION))

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  _tx_initialize_low_level
    .thumb_func
.type _tx_initialize_low_level, function
_tx_initialize_low_level:

    CPSID   i                                   /* no interrupts while initialising */

    /* Enable CP10/CP11 so the hard-float code generated with -mfpu=fpv5-d16
       actually works; otherwise the first FP instruction faults. */
    LDR     r0, =0xE000ED88                     /* CPACR */
    LDR     r1, [r0]
    ORR     r1, r1, #(0xF << 20)
    STR     r1, [r0]
    DSB
    ISB

    /* Relocate the vector table to g_pfnVectors. */
    MOV     r0, #0xE000E000
    LDR     r1, =g_pfnVectors
    STR     r1, [r0, #0xD08]                    /* VTOR */

    /* Enable the DWT cycle counter: free, exact timing for measurements. */
    LDR     r0, =0xE0001000
    LDR     r1, [r0]
    ORR     r1, r1, #1
    STR     r1, [r0]

    /* ThreadX needs the initial stack pointer from the vector table. */
    LDR     r0, =_tx_thread_system_stack_ptr
    LDR     r1, =g_pfnVectors
    LDR     r1, [r1]
    STR     r1, [r0]

    /* SysTick: TX_TIMER_TICKS_PER_SECOND = 100 in tx_user.h. */
    MOV     r0, #0xE000E000
    MOV     r1, #0
    STR     r1, [r0, #0x18]                     /* SysTick VAL = 0                */
    LDR     r1, =(400000000 / 100 - 1)          /* 10 ms at 400 MHz               */
    STR     r1, [r0, #0x14]                     /* SysTick LOAD                   */
    MOV     r1, #0x7                            /* CLKSOURCE | TICKINT | ENABLE   */
    STR     r1, [r0, #0x10]                     /* SysTick CTRL                   */

    /* Handler priorities, same values as the Microsoft template. */
    LDR     r1, =0x00000000                     /* MemManage/BusFault/UsageFault  */
    STR     r1, [r0, #0xD18]                    /* SHPR1                          */
    LDR     r1, =0xFF000000                     /* SVCall lowest                  */
    STR     r1, [r0, #0xD1C]                    /* SHPR2                          */
    LDR     r1, =0x40FF0000                     /* SysTick / PendSV lowest        */
    STR     r1, [r0, #0xD20]                    /* SHPR3                          */

    BX      lr

/* --- vector shells ------------------------------------------------------- */

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  __tx_BadHandler
    .thumb_func
.type __tx_BadHandler, function
__tx_BadHandler:
    B       __tx_BadHandler

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  __tx_IntHandler
    .thumb_func
.type __tx_IntHandler, function
__tx_IntHandler:
    PUSH    {r0,lr}
#if (defined(TX_ENABLE_EXECUTION_CHANGE_NOTIFY) || defined(TX_EXECUTION_PROFILE_ENABLE))
    BL      _tx_execution_isr_enter
#endif
    /* user interrupt work goes here */
#if (defined(TX_ENABLE_EXECUTION_CHANGE_NOTIFY) || defined(TX_EXECUTION_PROFILE_ENABLE))
    BL      _tx_execution_isr_exit
#endif
    POP     {r0,lr}
    BX      lr

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  SysTick_Handler
    .thumb_func
.type SysTick_Handler, function
SysTick_Handler:
    PUSH    {r0,lr}
#if (defined(TX_ENABLE_EXECUTION_CHANGE_NOTIFY) || defined(TX_EXECUTION_PROFILE_ENABLE))
    BL      _tx_execution_isr_enter
#endif
    BL      _tx_timer_interrupt
#if (defined(TX_ENABLE_EXECUTION_CHANGE_NOTIFY) || defined(TX_EXECUTION_PROFILE_ENABLE))
    BL      _tx_execution_isr_exit
#endif
    POP     {r0,lr}
    BX      lr

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  __tx_NMIHandler
    .thumb_func
.type __tx_NMIHandler, function
__tx_NMIHandler:
    B       __tx_NMIHandler

    .section .text
    .balign 4
    .syntax unified
    .eabi_attribute Tag_ABI_align_preserved, 1
    .global  __tx_DBGHandler
    .thumb_func
.type __tx_DBGHandler, function
__tx_DBGHandler:
    B       __tx_DBGHandler

    .end

#endif
