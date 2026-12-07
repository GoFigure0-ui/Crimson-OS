/* acpi.h — power off through ACPI. */
#ifndef ACPI_H
#define ACPI_H

/* Switches the machine off. Returns only if that didn't work. */
void acpi_power_off(void);

#endif
