# C Coding Conventions

1. **Standard**: C11 (`-std=c11 -D_POSIX_C_SOURCE=200809L`) with `-Wall -Wextra -Werror -pedantic`.
2. **Naming**:
   - Public types: `edm_<module>_<name>_t` (e.g., `edm_device_record_t`).
   - Public functions: `edm_<module>_<action>()` (except specified registry verbs `register_device`, `unregister_device`, `find_device`, `list_devices`, `update_device_status`, `update_device_capabilities`).
   - Macros & enum constants: `EDM_<CATEGORY>_<NAME>`.
3. **Error Handling**:
   - Functions return `edm_err_t` (`EDM_OK == 0`, negative values on failure).
   - Output values are passed via `out_*` pointer parameters; never return heap pointers without documenting ownership.
4. **Memory & File Descriptors**:
   - Every `malloc`/`calloc` has a paired `free` in a single cleanup path (`goto cleanup` pattern for multi-resource initialization).
   - Initialize `fd = -1` and reset to `-1` immediately after `close(fd)` to prevent double-close bugs.
5. **Synchronization**:
   - Document lock ordering wherever two mutexes may be held simultaneously (Global Registry lock -> Per-Device lock -> Event Engine lock; never acquire in reverse).
   - Never perform blocking I/O or sleep while holding the global registry mutex.
6. **Comments**:
   - Doxygen-style header comments on public APIs.
   - Inline comments explain *why* (race avoidance, kernel behavior, memory ownership), never *what*.
