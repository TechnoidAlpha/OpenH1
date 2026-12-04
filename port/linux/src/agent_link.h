/*
AGENT_LINK.H

The agent link (agent_link.c, debug.agent_link): a developer's tool, off by
default, through which a script on this machine messages the player and
reads the answers, by two files in the data root's agent/ folder.
*/

#ifndef AGENT_LINK_H
#define AGENT_LINK_H

/* debug.agent_link on (read again as the settings change) */
int agent_link_on(void);
/* each frame, on the game's thread (network_chat_update): the inbox read
for new lines once a second, each shown (network_chat_agent_message) */
void agent_link_update(void);
/* a message waits for its answer: 1 if one does; its choices' count and
each (NULL past the last) */
int agent_link_waiting(void);
int agent_link_choice_count(void);
const char *agent_link_choice(int index);
/* the player's answer, to the newest message waiting (none waiting: a line
of the player's own, its id null): text, and how it was given ("key":
a choice's key, its index from 0 in choice; "chat": typed, choice -1);
written to the outbox */
void agent_link_reply(const char *text, const char *how, int choice);
/* a report saved (report.c, F8): its zip's whole path, and the note typed
with it (NULL or empty: none); an "f8" event written to the outbox with
the demo being recorded and the map (none as the game exits: its state may
be gone) */
void agent_link_report_saved(const char *path, const char *note, int exiting);

#endif
