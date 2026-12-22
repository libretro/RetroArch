/* Force every object into the same chain, including the all-zero object.
 * Occupancy uses object indices, so zero is a valid hash. */
#define uint32s_hash_bytes(bytes, len) ((void)(bytes), (void)(len), 0u)
