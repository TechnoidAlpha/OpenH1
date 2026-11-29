/*
SAVED_GAME_WRITER.H

A checkpoint's file written on a thread of its own (saved_game_writer.c).
*/

#ifndef SAVED_GAME_WRITER_H
#define SAVED_GAME_WRITER_H

/* writes the image to the file (an Xbox path) on the writer's thread, after
the write before it (queued behind it: one at most, a third waits for the
first): the image must stay as it is until saved_game_writer_release (or
saved_game_writer_wait) returns for it */
void saved_game_writer_begin(char const *xbox_path, void const *image, unsigned long size);
/* the image of the last write also written to this file (an Xbox path), on
the writer's thread after it, in the same way: a network co-op host's own
saved game, a kept checkpoint (two such copies of one write at most, in the
order asked). Its failure is logged, not returned by saved_game_writer_wait,
which waits for it too */
void saved_game_writer_copy(char const *xbox_path);
/* an image packed for its file (the packed bytes, malloc'd, and their
size; NULL if it could not be): called on the writer's thread */
typedef void *(*saved_game_pack_proc)(void const *image, unsigned long size, unsigned long *packed_size);
/* saved_game_writer_copy, the copy packed first (pack: NULL, as it is) */
void saved_game_writer_copy_packed(char const *xbox_path, saved_game_pack_proc pack);
/* waits until the writer no longer holds the image (being written, or
queued): it may then be changed or freed */
void saved_game_writer_release(void const *image);
/* waits for every write handed over, if any: 0 if the last write succeeded
(or there was none), else its errno */
int saved_game_writer_wait(void);

#endif
