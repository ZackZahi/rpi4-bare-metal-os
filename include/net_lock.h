// net_lock.h - For the files that use lwIP: one task at a time

#ifndef NET_LOCK_H
#define NET_LOCK_H

// A mutex around all of lwIP. Not while holding the filesystem's mutex.
void net_lock(void);

// Also delivers what the system has sent to itself, so this can call everything that lwIP
// calls when a packet arrives
void net_unlock(void);

// Set this while holding it if programs should look again at their sockets. net_unlock() tells them.
extern int net_changed;

// There was no room for a frame, and nothing has been sent since
extern int net_full;

#endif // NET_LOCK_H
