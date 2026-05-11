/* Linker script for SEGGER Flash Loader (MDR1206FI RISC-V) */

/* Указываем архитектуру и формат выходного файла */
OUTPUT_FORMAT("elf32-littleriscv", "elf32-littleriscv", "elf32-littleriscv")
OUTPUT_ARCH(riscv)

/* Точка входа не важна для J-Link, но полезна, чтобы линковщик не ругался */
ENTRY(SEGGER_FL_Prepare)

/* Specify the memory areas. */
MEMORY
{
    RAM  (xrw)     : ORIGIN = 0x40000000, LENGTH = 64K
}

SECTIONS
{
    /*
       Секция PrgCode.
       ОБЯЗАТЕЛЬНО должна идти первой.
       ОБЯЗАТЕЛЬНО должна начинаться с таблицы функций.
    */
    PrgCode :
    {
        . = ALIGN(4);
        /* Сначала кладем таблицу указателей (решение проблемы конфликта типов) */
        KEEP(*(PrgCodeTable))

        /* Затем основной код алгоритма */
        KEEP(*(PrgCode))

        /* Затем весь остальной код и константы.
           ВАЖНО: .ramtext — секция для __RAM_TEXT_NOINLINE функций SPL (FLASH_ErasePage,
           FLASH_ProgramWordBurst и т.д.). Без этой строки они становятся orphan-секциями
           и попадают после DevDscr, нарушая структуру ELF. */
        *(.text .text.* .ramtext .ramtext.*)
        *(.rodata .rodata.*)
        *(.srodata .srodata.*) /* Секция для малых данных read-only в RISC-V */

        . = ALIGN(4);
    } > RAM

    /*
       Секция PrgData.
       Здесь лежат глобальные переменные.
    */
    PrgData :
    {
        . = ALIGN(4);
        /* Заглушка Global Pointer для компилятора, если он вдруг сгенерирует gp-относительные инструкции */
        __global_pointer$ = . + 0x800;

        /* Инициализированные данные */
        *(.data .data.*)
        *(.sdata .sdata.*) /* Секция для малых данных (gp-relative) в RISC-V */

        /* Неинициализированные данные (BSS) */
        /* J-Link сам не чистит BSS, поэтому лучше избегать статических переменных = 0,
           либо чистить их вручную в Init(), если это критично. */
        . = ALIGN(4);
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM

    /*
       Секция DevDscr.
       Содержит структуру FlashDevice. Должна быть в конце.
    */
    DevDscr :
    {
        . = ALIGN(4);
        KEEP(*(DevDscr))
        . = ALIGN(4);
    } > RAM

    /*
       Отбрасываем всё лишнее, чтобы уменьшить размер файла
       и убрать ARM-специфичные артефакты, если они вдруг появятся.
    */
    /DISCARD/ :
    {
        *(.eh_frame)
        *(.riscv.attributes)
        *(.comment)
        *(.note.GNU-stack)
        *(.init)
        *(.fini)
    }
}
