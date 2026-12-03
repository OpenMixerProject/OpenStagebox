.syntax unified
.thumb

.section .vectors,"a",%progbits
.balign 256
.global s16_vectors
s16_vectors:
    .word __stack_top, Reset_Handler
    .rept 5                      /* NMI, HardFault, MemManage, BusFault, UsageFault */
    .word Unexpected_Handler
    .endr
    .word 0, 0, 0, 0            /* Reserved: stock metadata is NOT copied here. */
    .word Unexpected_Handler   /* SVCall */
    .word Unexpected_Handler   /* DebugMonitor */
    .word 0                     /* Reserved */
    .word Unexpected_Handler   /* PendSV */
    .word SysTick_Handler      /* SysTick: 1 ms, board.c */
    .rept 40                     /* Through stock slot 55; no external IRQ enabled. */
    .word Unexpected_Handler
    .endr

.section .text.Reset_Handler,"ax",%progbits
.global Reset_Handler
.type Reset_Handler,%function
.thumb_func
Reset_Handler:
    cpsid i
    ldr r0, =__stack_top
    msr msp, r0
    movs r0, #0
    msr control, r0              /* Use MSP in privileged Thread mode. */
    isb

    ldr r0, =s16_vectors
    ldr r1, =0xe000ed08          /* Cortex-M SCB VTOR; no board peripheral access. */
    str r0, [r1]
    dsb
    isb

    ldr r0, =__data_load
    ldr r1, =__data_start
    ldr r2, =__data_end
1:  cmp r1, r2
    bhs 2f
    ldr r3, [r0], #4
    str r3, [r1], #4
    b 1b

2:  ldr r1, =__bss_start
    ldr r2, =__bss_end
    movs r3, #0
3:  cmp r1, r2
    bhs 4f
    str r3, [r1], #4
    b 3b

4:  bl s16_controller_main
    b s16_park
.size Reset_Handler, . - Reset_Handler

.global Unexpected_Handler
.type Unexpected_Handler,%function
.thumb_func
Unexpected_Handler:
    cpsid i
    b s16_park
.size Unexpected_Handler, . - Unexpected_Handler

.global s16_park
.type s16_park,%function
.thumb_func
s16_park:
    wfi
    b s16_park
.size s16_park, . - s16_park
