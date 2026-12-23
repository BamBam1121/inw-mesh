// src/m9/io_expander.h lets go of the S3's USB pad with this; there is none on a PC.
#pragma once
#define USB_SERIAL_JTAG_CONF0_REG 0
#define USB_SERIAL_JTAG_USB_PAD_ENABLE 0
#define REG_CLR_BIT(reg, bit) ((void)0)
