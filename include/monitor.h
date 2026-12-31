// monitor.h - A small console inside the kernel

#ifndef MONITOR_H
#define MONITOR_H

// Read and run commands until the user types "exit". For the kernel's own task,
// while no process has the keyboard.
void monitor_run(void);

#endif // MONITOR_H
