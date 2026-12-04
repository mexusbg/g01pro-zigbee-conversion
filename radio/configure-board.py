"""Apply the G01Pro's ZS3L wiring to generated Silicon Labs project headers."""

import re
import sys
from pathlib import Path


BOARD_CONFIG = {
    "sl_iostream_usart_vcom_config.h": {
        "SL_IOSTREAM_USART_VCOM_BAUDRATE": "115200",
        "SL_IOSTREAM_USART_VCOM_RX_BUFFER_SIZE": "128",
        "SL_IOSTREAM_USART_VCOM_FLOW_CONTROL_TYPE": "usartHwFlowControlCtsAndRts",
        "SL_IOSTREAM_USART_VCOM_PERIPHERAL": "USART0",
        "SL_IOSTREAM_USART_VCOM_PERIPHERAL_NO": "0",
        "SL_IOSTREAM_USART_VCOM_TX_PORT": "gpioPortD",
        "SL_IOSTREAM_USART_VCOM_TX_PIN": "0",
        "SL_IOSTREAM_USART_VCOM_RX_PORT": "gpioPortD",
        "SL_IOSTREAM_USART_VCOM_RX_PIN": "1",
        "SL_IOSTREAM_USART_VCOM_CTS_PORT": "gpioPortA",
        "SL_IOSTREAM_USART_VCOM_CTS_PIN": "3",
        "SL_IOSTREAM_USART_VCOM_RTS_PORT": "gpioPortA",
        "SL_IOSTREAM_USART_VCOM_RTS_PIN": "4",
    },
    "sl_clock_manager_oscillator_config.h": {
        "SL_CLOCK_MANAGER_HFXO_EN": "1",
        "SL_CLOCK_MANAGER_HFXO_FREQ": "38400000",
        "SL_CLOCK_MANAGER_HFXO_CTUNE": "128",
    },
    "sl_clock_manager_tree_config.h": {
        "SL_CLOCK_MANAGER_DEFAULT_HF_CLOCK_SOURCE": "SL_CLOCK_MANAGER_DEFAULT_HF_CLOCK_SOURCE_HFXO",
    },
    "nvm3_default_config.h": {"NVM3_DEFAULT_NVM_SIZE": "32768"},
}


def configure(project_dir):
    for header, settings in BOARD_CONFIG.items():
        path = project_dir / "config" / header
        content = path.read_text(encoding="utf-8")
        for name, value in settings.items():
            definition = rf"^[ \t]*(?://[ \t]*)?#define[ \t]+{name}[ \t]+[^\n]*$"
            content, count = re.subn(definition, f"#define {name} {value}", content, flags=re.MULTILINE)
            if count != 1:
                raise ValueError(f"Expected a single {name} definition in {path}, got {count}")
        if header == "sl_iostream_usart_vcom_config.h":
            content = content.replace('#warning "IO Stream USART peripheral not configured"\n', "")
        path.write_text(content, encoding="utf-8")


if __name__ == "__main__":
    configure(Path(sys.argv[1]))
