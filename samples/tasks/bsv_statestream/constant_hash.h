/* Forced in with -include by the collision build of this sample: every
 * object hashes alike, so each insert lands in one bucket and the
 * buckets' own growth, and its failure, is exercised.  Not 0: rhmap
 * takes key 0 for an empty slot, so nothing hashed to it is ever found
 * and no two objects would share a bucket. */
#define uint32s_hash_bytes(bytes, len) ((void)(bytes), (void)(len), 1u)
