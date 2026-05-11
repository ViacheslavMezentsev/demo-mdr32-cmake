# SEGGER Flash Loader для Миландр MDR32VF0xI (MDR1206FI)

В данном проекте реализован кастомный Flash Loader (алгоритм прошивки) для микроконтроллера **Миландр MDR1206FI** (ядро RISC-V RV32), который позволяет отладчику **SEGGER J-Link** (аппаратной версии V11 и выше) выполнять операции стирания, записи и верификации встроенной Flash-памяти чипа напрямую.

Проект создан на основе документации SEGGER и спецификаций Миландр (MDR1206FI-041-073).

## Особенности реализации

* **Аппаратные тайминги:** Для отсчета точных интервалов программирования (`Tprog`, `Terase`) используется аппаратный счетчик циклов RISC-V (`mcycle`). Это гарантирует абсолютную точность задержек при исполнении кода из RAM.
* **Прямой доступ к регистрам:** Операции с Flash-памятью реализованы через прямое управление регистрами контроллера (`FLASH_CMD`, `FLASH_ADR`, `FLASH_DI`), обходя ошибки встроенной библиотеки SPL, связанные с затиранием битов `FLASH_LATENCY`.
* **Телеметрия в UART:** В Release-сборке загрузчик выдает подробный лог своих действий в UART1 на скорости **460800 baud** (8-N-1), а также зажигает светодиод (PD15) на время работы. При зависании шины вывод осуществляется "тихо", не блокируя процесс прошивки.
* **ChunkSize = 4:** Описание карты памяти оптимизировано так, чтобы J-Link сбрасывал внутренний таймаут после записи каждого 32-битного слова, предотвращая ошибки типа "Timeout while programming sector".

## Структура проекта

* `src/loader.c` — исходный код алгоритмов стирания, записи и верификации.
* `loader.ld` — специальный скрипт линковщика для размещения секций `PrgCode`, `PrgData` и `DevDscr` в ОЗУ микроконтроллера, как того требует J-Link.
* `SEGGER/JLinkDevices/Milandr/` — директория с готовыми конфигурационными файлами:
  * `MDR1206FI.xml` — файл описания устройства и карты памяти для J-Link.
  * `MDR1206FI.jlinkscript` — скрипт инициализации JTAG-цепочки и сброса.

## Сборка загрузчика

1. Откройте папку проекта в VS Code.
2. Соберите проект через CMake (используется тулчейн `gcc-riscv-none-elf`):
    * Выберите конфигурацию **Release**.
    * Нажмите **Build**.
3. После успешной сборки в папке `build/Release` появится файл `segger-flash-loader.elf`.
    * Размер бинарника оптимизирован и с запасом помещается в RAM микроконтроллера.

## Установка и интеграция с J-Link

Чтобы J-Link "увидел" микроконтроллер MDR1206FI и знал, как его прошивать, необходимо добавить файлы описания в системную директорию SEGGER.

### Шаг 1: Копирование файлов

Вам понадобятся файлы из папки `SEGGER/JLinkDevices/Milandr/` этого репозитория.

1. Откройте проводник и перейдите в папку настроек пользователя J-Link:
    * Windows: `%AppData%\SEGGER\JLinkDevices\` *(Обычно это `C:\Users\<User>\AppData\Roaming\SEGGER\JLinkDevices\`)*
    * Linux: `$HOME/.config/SEGGER/JLinkDevices/`
2. Скопируйте туда папку `Milandr` целиком.
3. Переименуйте собранный вами `segger-flash-loader.elf` в `loader.elf` и положите его в эту же папку `Milandr` (рядом с `.xml` и `.jlinkscript`).

> **Важно:** Убедитесь, что в скопированном файле `MDR1206FI.xml` путь к загрузчику указан просто по имени файла:
>
> ```xml
> Loader="loader.elf"
> ```

### Шаг 2: Настройка отладочной платы (КРИТИЧНО)

Для успешной отладки и загрузки кода во Flash-память встроенный BootROM контроллера должен находиться в штатном режиме.
На плате **MDR1206FI-Mini** переведите DIP-переключатель **SA1** в положение:

* `MODE0` = **OFF**
* `MODE1` = **OFF**

### Шаг 3: Настройка VS Code (Cortex-Debug)

Стандартные скрипты сброса J-Link обрывают JTAG-соединение на данном RISC-V контроллере, а попытка GDB установить программные точки останова во Flash-память приводит к сбоям.

Для идеальной отладки вашего пользовательского приложения используйте следующую конфигурацию в `launch.json`:

```json
    {
        "name" : "Debug Flash (gdb/jlink)",
        "cwd" : "${workspaceRoot}",
        "executable" : "${config:executable}",
        "interface": "jtag",
        "request" : "launch",
        "type" : "cortex-debug",
        "servertype" : "jlink",
        "device" : "${config:device}",
        "preLaunchTask" : "CMake: build",
        "runToEntryPoint" : "main",
        "overrideLaunchCommands": [ "load", "monitor halt" ],
        "svdFile" : "${config:svdFile}",
        "liveWatch": { "enabled": false, "samplesPerSecond": 2 }
    },
    {
        "name": "Debug RAM (gdb/jlink)",
        "cwd": "${workspaceRoot}",
        "executable": "${config:executable}",
        "interface": "jtag",
        "request": "launch",
        "type": "cortex-debug",
        "servertype": "jlink",
        "device": "${config:device}",
        "preLaunchTask": "CMake: build",
        "overrideLaunchCommands": [
            "monitor halt",          // Останавливаем ядро
            "load",                  // Загружаем ELF в RAM (0x40000000)
            "monitor halt",          // Повторный halt — гарантируем остановку после load
            "monitor exec SetRTTSearchRanges 0x40010000 0x8000",
            "set $pc = &_start",
            //"set $pc = 0x40000000",  // Явно выставляем PC на начало RAM (стартовый адрес RAM+J режима)
            "break main",            // Брейкпоинт на main через GDB (обход проблемы с кодировкой)
            "continue"               // Запускаем до main
        ],
        // НЕ используем runToEntryPoint — из-за бага кодировки CP1252/UTF-32 в этой версии GDB
        // "runToEntryPoint": "main",
        "showDevDebugOutput": "raw", // Временно включить для диагностики
        "svdFile": "${config:svdFile}",
        "liveWatch": { "enabled": false, "samplesPerSecond": 2 }
    },
```
