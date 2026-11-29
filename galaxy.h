#pragma once

// Call startmap_install_hooks before the trampoline page is made executable.
// Call startmap_hooks_ready after that page is readable and executable.

#ifdef __cplusplus
extern "C" {
#endif

int startmap_install_hooks(void);
void startmap_hooks_ready(void);

#ifdef __cplusplus
}
#endif
