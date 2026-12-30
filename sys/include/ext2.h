#pragma once

struct blkdev;
struct fs;

// null if it is not ext2
struct fs *ext2_mount(struct blkdev *dev, bool read_only);
bool ext2_is_clean(struct blkdev *dev); // its superblock says cleanly unmounted
int ext2_read_uuid(struct blkdev *dev, char out[37]); // -1 if it is not ext2
