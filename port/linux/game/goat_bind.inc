/* goat_bind.inc: GOAT Settings' bind rows (display.goat_menus), included in
goat_settings.inc. The CONTROLS tab has, beside KEY BINDINGS › and BUTTON
REMAPPING ›, which still open their pages, every action of those pages as a
row of its own, under its group's heading: a row of kind "bind" in the tab's
model (tools/port_settings.py's GOAT_BINDS), its key "keys" or "buttons",
listed as those rows (goat_bind_list), and shown while the tab shows the row
that opens its page. A change is a change waiting (settings_pending), as any
row's: APPLY writes it, X lets go of it, B lets go of them all, and RESET ALL
puts the defaults back as changes waiting.

A key binding's row is its control's (menu_functions.c's controls[]): its two
keys side by side, left and right choosing one, A (or a click on one) taking
the next key pressed for it as Key Bindings' page does (control_capture_poll:
a key taken comes off the other controls of its seat, and a game control
keeps a key). Its change waiting is its setting's ("controls.fire": "Left
Ctrl, C").

A button's row is a pad action's (controller_remap_menu.inl's) for the player
PLAYER shows: its button, left and right stepping it, A taking the next
button pressed on that player's controller; a button another action has is
put here only once A says so, that one left unbound, as Button Remapping's
page does. Its change waiting is "pad.p<player>.<action>" = its button;
APPLY writes the player's whole layout (goat_pad_write, through
setting_write), a layout that is the profile's preset again as none. */

enum
{
	GOAT_BIND_NONE,
	/* (a key binding's row: bind its control + 1) */
	GOAT_BIND_KEY,
	/* (a pad action's row: bind its action + 1) */
	GOAT_BIND_PAD,
	/* (the player whose buttons are shown) */
	GOAT_BIND_PLAYER,
	GOAT_BIND_RESET_KEYS,
	GOAT_BIND_RESET_PAD
};

/* the keys' groups, as Key Bindings' SHOW names them (controls[]'s group) */
static char const *const goat_key_groups[] = { "MOVEMENT", "WEAPONS", "ACTIONS", "COMMUNICATION", "VEHICLES" };

/* (a change waiting's name for a pad action: "pad.p1.7") */
#define GOAT_PAD_PREFIX "pad.p"
/* (actions let through only so long after a key or a button was taken: the
press that gave it is not the menu's too) */
#define GOAT_BIND_SETTLE_MILLISECONDS 250
/* (a key or a button being taken given up on, nothing changed, after so long
with nothing pressed: a player with only a controller is never left on a
key's PRESS) */
#define GOAT_BIND_CAPTURE_MILLISECONDS 5000

static struct
{
	/* the player whose buttons are shown (0 to 3) */
	short port;
	/* the row whose key or button is being taken: its kind and bind, else
	GOAT_BIND_NONE */
	short capturing_kind, capturing;
	/* a pad action's button that another action has, waiting for A: its
	action (NONE: none), the button and the action that has it */
	short proposed, proposed_button, proposed_conflict;
	/* the key of a binding's row left and right choose (0 or 1) */
	short slot;
	/* when a key or a button was taken last (0: not lately), and when the
	one being taken began to be waited for */
	unsigned long ended, began;
	/* the key just taken off another action ("E TAKEN FROM ACTION"), for the
	help, and when */
	char taken[96];
	unsigned long taken_time;
	/* each control's keys as kept (setting_text's, as control_bindings_text
	writes them), read again as the settings or player 1's profile change, or
	the changes waiting are written */
	char stored[NUMBEROF(controls)][2 * CONTROL_NAME_LENGTH + 4];
	boolean stored_known;
	unsigned long stored_changes;
	long stored_profile;
	short pending_seen;
} goat_bind = { 0, GOAT_BIND_NONE, NONE, NONE, 0, NONE, 0 };

static void goat_wide_narrow(wchar_t const *wide, char *text, unsigned long size)
{
	unsigned long index;

	for (index = 0; wide[index] && index + 1 < size; index++)
		text[index] = (char)(wide[index] < 128 ? wide[index] : '?');
	text[index] = 0;
}

/* ---- keys ---- */

/* a control's keys' text as control_bindings_text writes it ("Left Ctrl, C"),
the working bindings left as they were */
static void goat_key_normal(short control, char const *text, char *normal, unsigned int size)
{
	char held[CONTROL_BINDINGS][CONTROL_NAME_LENGTH];

	memcpy(held, controls_screen.bindings[control], sizeof(held));
	control_bindings_read(control, text);
	control_bindings_text(control, normal, size);
	memcpy(controls_screen.bindings[control], held, sizeof(held));
}

static void goat_keys_stored(void)
{
	long profile = player_ui_get_active_player_profile_index(0);
	short control;

	if (goat_bind.stored_known && goat_bind.stored_changes == config_changes() && goat_bind.stored_profile == profile &&
		!(goat_bind.pending_seen && !settings_pending.count))
	{
		goat_bind.pending_seen = settings_pending.count;
		return;
	}
	for (control = 0; control < NUMBEROF(controls); control++)
	{
		char text[128];

		if (!setting_text(controls[control].setting, text, sizeof(text), FALSE))
			text[0] = 0;
		goat_key_normal(control, text, goat_bind.stored[control], sizeof(goat_bind.stored[control]));
	}
	goat_bind.stored_known = TRUE;
	goat_bind.stored_changes = config_changes();
	goat_bind.stored_profile = profile;
	goat_bind.pending_seen = settings_pending.count;
}

/* a control's keys as Settings shows them: its change waiting, else kept */
static char const *goat_key_text(short control)
{
	char const *pending = settings_pending_value(controls[control].setting);

	goat_keys_stored();
	return pending ? pending : goat_bind.stored[control];
}

/* every control's keys shown, into Key Bindings' working bindings
(controls_screen's), for control_capture_poll to change */
static void goat_keys_load(void)
{
	short control;

	for (control = 0; control < NUMBEROF(controls); control++)
		control_bindings_read(control, goat_key_text(control));
}

/* a key just taken: the action it came off ("E TAKEN FROM ACTION", "" for
none); before goat_keys_keep, the others' keys shown still their keys
before */
static void goat_keys_taken_notice(short taken, short slot, char *notice, unsigned long size)
{
	char key[CONTROL_NAME_LENGTH + 8], label[64];
	short control;

	notice[0] = 0;
	if (taken < 0 || taken >= NUMBEROF(controls) || !controls_screen.bindings[taken][slot][0])
		return;
	for (control = 0; control < NUMBEROF(controls); control++)
	{
		char before[2 * CONTROL_NAME_LENGTH + 4], after[2 * CONTROL_NAME_LENGTH + 4];
		short index;

		if (control == taken)
			continue;
		snprintf(before, sizeof(before), "%s", goat_key_text(control));
		control_bindings_text(control, after, sizeof(after));
		if (!strcmp(before, after))
			continue;
		halo_input_shown_name(controls_screen.bindings[taken][slot], key, sizeof(key));
		goat_wide_narrow(controls[control].label, label, sizeof(label));
		snprintf(notice, size, "%s TAKEN FROM %s", key, label);
		for (index = 0; notice[index]; index++)
			notice[index] = (char)toupper((unsigned char)notice[index]);
		return;
	}
}

/* the working bindings as changes waiting: each control's that differs from
its kept keys, the others' let go of */
static void goat_keys_keep(void)
{
	short control;

	goat_keys_stored();
	for (control = 0; control < NUMBEROF(controls); control++)
	{
		char text[2 * CONTROL_NAME_LENGTH + 4];

		control_bindings_text(control, text, sizeof(text));
		if (!strcmp(text, goat_bind.stored[control]))
			settings_pending_remove(controls[control].setting);
		else
			settings_pending_set(controls[control].setting, text);
	}
}

/* a control's working keys (goat_key_text's), as controls_screen's are */
static void goat_key_bindings(short control, char bindings[CONTROL_BINDINGS][CONTROL_NAME_LENGTH])
{
	char held[CONTROL_BINDINGS][CONTROL_NAME_LENGTH];

	memcpy(held, controls_screen.bindings[control], sizeof(held));
	control_bindings_read(control, goat_key_text(control));
	memcpy(bindings, controls_screen.bindings[control], sizeof(held));
	memcpy(controls_screen.bindings[control], held, sizeof(held));
}

/* a control's key in a slot (as the keyboard's layout labels it), empty
without one */
static void goat_key_slot(short control, short slot, char *shown, unsigned int size)
{
	char bindings[CONTROL_BINDINGS][CONTROL_NAME_LENGTH];

	goat_key_bindings(control, bindings);
	shown[0] = 0;
	if (bindings[slot][0])
		halo_input_shown_name(bindings[slot], shown, size);
}

/* the other action of its own seat one of a control's keys is also on, NONE
for none, the key's slot in *slot: a clash, which only an edited
config.toml makes, since a key put on a row comes off the others of its seat
(control_capture_poll) */
static short goat_key_clash(short control, short *slot)
{
	char own[CONTROL_BINDINGS][CONTROL_NAME_LENGTH], theirs[CONTROL_BINDINGS][CONTROL_NAME_LENGTH];
	short other, own_slot, their_slot;

	goat_key_bindings(control, own);
	for (other = 0; other < NUMBEROF(controls); other++)
	{
		if (other == control || controls[other].seat != controls[control].seat)
			continue;
		goat_key_bindings(other, theirs);
		for (own_slot = 0; own_slot < CONTROL_BINDINGS; own_slot++)
		{
			if (!own[own_slot][0])
				continue;
			for (their_slot = 0; their_slot < CONTROL_BINDINGS; their_slot++)
			{
				if (theirs[their_slot][0] && (control_binding_taken_by(theirs[their_slot], own[own_slot]) ||
					control_binding_taken_by(own[own_slot], theirs[their_slot])))
				{
					*slot = own_slot;
					return other;
				}
			}
		}
	}
	return NONE;
}

/* RESET ALL's: every control's default keys as changes waiting */
static void goat_keys_defaults(void)
{
	short control;

	for (control = 0; control < NUMBEROF(controls); control++)
	{
		char text[128];

		if (!config_default(controls[control].setting, text, sizeof(text)))
			text[0] = 0;
		control_bindings_read(control, text);
	}
	goat_keys_keep();
}

/* ---- buttons ---- */

/* a pad change waiting's player and action (FALSE: not one) */
static boolean goat_pad_name(char const *name, short *port, short *action)
{
	int read_port, read_action;
	char end;

	if (strncmp(name, GOAT_PAD_PREFIX, strlen(GOAT_PAD_PREFIX)) ||
		sscanf(name + strlen(GOAT_PAD_PREFIX), "%d.%d%c", &read_port, &read_action, &end) != 2 ||
		read_port < 1 || read_port > 4 || read_action < 0 || read_action >= CONTROLLER_REMAP_ACTIONS)
	{
		return FALSE;
	}
	*port = (short)(read_port - 1);
	*action = (short)read_action;
	return TRUE;
}

/* a player's layout as kept: their own, else their profile's preset */
static void goat_pad_kept(short port, unsigned char *buttons)
{
	controller_remap_profile(port, buttons);
	controller_remap_read(port, buttons);
}

/* a player's layout as shown: as kept, each of their changes waiting put on
it in turn (a button put on an action comes off the one that had it:
controller_remap_assign), but the change waiting skip (NONE: none); whether
it is not their profile's preset */
static boolean goat_pad_layout_skip(short port, short skip, unsigned char *buttons)
{
	unsigned char preset[CONTROLLER_REMAP_ACTIONS];
	short index;

	goat_pad_kept(port, buttons);
	for (index = 0; index < settings_pending.count; index++)
	{
		short entry_port, action;

		if (index != skip && goat_pad_name(settings_pending.entries[index].name, &entry_port, &action) &&
			entry_port == port)
		{
			controller_remap_assign(buttons, action, atoi(settings_pending.entries[index].value));
		}
	}
	controller_remap_profile(port, preset);
	return memcmp(buttons, preset, sizeof(preset)) != 0;
}

static boolean goat_pad_layout(short port, unsigned char *buttons)
{
	return goat_pad_layout_skip(port, NONE, buttons);
}

/* whether a player has a change waiting */
static boolean goat_pad_pending(short port)
{
	short index, entry_port, action;

	for (index = 0; index < settings_pending.count; index++)
	{
		if (goat_pad_name(settings_pending.entries[index].name, &entry_port, &action) && entry_port == port)
			return TRUE;
	}
	return FALSE;
}

/* Button Remapping's page opened (pad_editor_begin): a player's layout with
their changes waiting on it, and whether it is their own; FALSE for a player
with none waiting, whose layout the page reads as ever */
static boolean goat_pad_shown(short port, unsigned char *buttons, boolean *custom)
{
	if (!goat_pad_pending(port))
		return FALSE;
	*custom = goat_pad_layout(port, buttons);
	return TRUE;
}

/* a player's changes waiting that change nothing let go of (a button stepped
back to the one kept) */
static void goat_pad_tidy(short port)
{
	unsigned char with[CONTROLLER_REMAP_ACTIONS], without[CONTROLLER_REMAP_ACTIONS];
	short index;

	goat_pad_layout(port, with);
	for (index = (short)(settings_pending.count - 1); index >= 0; index--)
	{
		short entry_port, action;

		if (!goat_pad_name(settings_pending.entries[index].name, &entry_port, &action) || entry_port != port)
			continue;
		goat_pad_layout_skip(port, index, without);
		if (!memcmp(with, without, sizeof(with)))
		{
			settings_pending_remove(settings_pending.entries[index].name);
			index = settings_pending.count;
		}
	}
}

static void goat_pad_set(short port, short action, int button)
{
	char name[48], value[16];

	snprintf(name, sizeof(name), GOAT_PAD_PREFIX "%d.%d", port + 1, action);
	snprintf(value, sizeof(value), "%d", button);
	settings_pending_set(name, value);
	goat_pad_tidy(port);
}

/* a button for an action of the player shown: put there, or (another action
has it) asked first */
static void goat_pad_propose(short action, int button)
{
	unsigned char buttons[CONTROLLER_REMAP_ACTIONS];
	int conflict;

	goat_pad_layout(goat_bind.port, buttons);
	conflict = button == CONTROLLER_REMAP_UNBOUND ? -1 : controller_remap_conflict(buttons, action, button);
	if (conflict >= 0)
	{
		goat_bind.proposed = action;
		goat_bind.proposed_button = (short)button;
		goat_bind.proposed_conflict = (short)conflict;
		return;
	}
	goat_pad_set(goat_bind.port, action, button);
}

/* the button's name on the player's controller ("UNBOUND": none) */
static void goat_pad_button_name(short port, int button, char *text, unsigned long size)
{
	struct controller_device device;

	controller_device_get(port, &device);
	snprintf(text, size, "%s", button == CONTROLLER_REMAP_UNBOUND ? "UNBOUND" :
		controller_layout_button_name(button, &device));
}

static boolean goat_pad_connected(short port)
{
	struct controller_device device;

	controller_device_get(port, &device);
	return device.instance != 0 || device.name[0] != 0;
}

/* RESET ALL's: the player's layout their profile's preset again, as changes
waiting (an action's that is not its preset's already) */
static void goat_pad_defaults(short port)
{
	unsigned char kept[CONTROLLER_REMAP_ACTIONS], preset[CONTROLLER_REMAP_ACTIONS];
	short index, action;

	for (index = (short)(settings_pending.count - 1); index >= 0; index--)
	{
		short entry_port;

		if (goat_pad_name(settings_pending.entries[index].name, &entry_port, &action) && entry_port == port)
			settings_pending_remove(settings_pending.entries[index].name);
	}
	goat_pad_kept(port, kept);
	controller_remap_profile(port, preset);
	for (action = 0; action < CONTROLLER_REMAP_ACTIONS; action++)
	{
		if (kept[action] != preset[action])
			goat_pad_set(port, action, preset[action]);
	}
}

/* setting_text's for a pad change waiting's name: the action's button kept
(default_value: the profile's preset's); FALSE for another name */
static boolean goat_pad_text(char const *name, char *text, unsigned int size, boolean default_value)
{
	unsigned char buttons[CONTROLLER_REMAP_ACTIONS];
	short port, action;

	if (!goat_pad_name(name, &port, &action))
		return FALSE;
	if (default_value)
		controller_remap_profile(port, buttons);
	else
		goat_pad_kept(port, buttons);
	snprintf(text, size, "%d", (int)buttons[action]);
	return TRUE;
}

/* setting_write's for a pad change waiting's name: the player's layout with
every change of theirs waiting (and this) written, as Button Remapping's OK
writes it (pad_editor_save): into their profile, else as their port's; the
same each time, for each of the player's changes written in turn */
static boolean goat_pad_write(char const *name, char const *value)
{
	unsigned char buttons[CONTROLLER_REMAP_ACTIONS], preset[CONTROLLER_REMAP_ACTIONS];
	char text[CONTROLLER_REMAP_TEXT] = { 0 }, folder[1024];
	short port, action;

	if (!goat_pad_name(name, &port, &action))
		return FALSE;
	goat_pad_layout(port, buttons);
	controller_remap_assign(buttons, action, atoi(value));
	controller_remap_profile(port, preset);
	if (memcmp(buttons, preset, sizeof(preset)))
	{
		controller_remap_format(buttons, text, sizeof(text));
		if (!text[0])
			return FALSE;
	}
	if (!strcmp(text, controller_remap_text(port)))
		return TRUE;
	if (player_settings_profile_folder(player_ui_get_active_player_profile_index(port), folder, sizeof(folder)))
		return config_profile_write(folder, "input.controller", text) != 0;
	return config_write(controller_remap_setting(port), text) != 0;
}

/* ---- the rows ---- */

/* what a model's bind row lists (its key: "keys" or "buttons";
GOAT_BIND_NONE for another) */
static short goat_bind_row_kind(struct halo_menu_model_row const *row)
{
	if (!row || !row->kind || strcmp(row->kind, "bind") || !row->key)
		return GOAT_BIND_NONE;
	if (!strcmp(row->key, "keys"))
		return GOAT_BIND_KEY;
	if (!strcmp(row->key, "buttons"))
		return GOAT_BIND_PAD;
	return GOAT_BIND_NONE;
}

/* whether a kind's rows have a change waiting (a pad's: any player's) */
static boolean goat_bind_kind_pending(short kind)
{
	short index, port, action;

	for (index = 0; index < settings_pending.count; index++)
	{
		char const *name = settings_pending.entries[index].name;

		if (kind == GOAT_BIND_KEY && !strncmp(name, "controls.", 9))
			return TRUE;
		if (kind == GOAT_BIND_PAD && goat_pad_name(name, &port, &action))
			return TRUE;
	}
	return FALSE;
}

/* a row of the table: a heading (row NULL), else a bind row */
static void goat_bind_add(struct halo_menu_model_screen const *tab, struct halo_menu_model_row const *row,
	short kind, short bind, char const *heading)
{
	struct goat_row *listed;

	if (goat.count >= GOAT_MAXIMUM_ROWS - 1)
		return;
	listed = &goat.rows[goat.count++];
	memset(listed, 0, sizeof(*listed));
	listed->heading = heading;
	if (!heading)
	{
		listed->page = tab;
		listed->row = row;
		listed->bind_kind = kind;
		listed->bind = bind;
	}
}

/* a bind row's rows listed, while the tab lists the row that opens its page
(a page a platform does not have, none): each group under its heading
("KEYS › MOVEMENT"), a button's under PLAYER's, then RESET ALL under its
own */
static void goat_bind_list(struct halo_menu_model_screen const *tab, struct halo_menu_model_row const *row)
{
	static char headings[2][8][40];
	short kind = goat_bind_row_kind(row);
	short groups = (short)(kind == GOAT_BIND_KEY ? NUMBEROF(goat_key_groups) : PAD_GROUPS);
	short which = (short)(kind == GOAT_BIND_KEY ? 0 : 1);
	short index, group;

	if (kind == GOAT_BIND_NONE || !row->open || groups > 6)
		return;
	for (index = 0; index < goat.count; index++)
	{
		if (goat.rows[index].row && goat.rows[index].row->open && !strcmp(goat.rows[index].row->open, row->open))
			break;
	}
	if (index == goat.count)
		return;
	if (kind == GOAT_BIND_PAD)
	{
		goat_bind_add(tab, row, kind, 0, "BUTTONS");
		goat_bind_add(tab, row, GOAT_BIND_PLAYER, 1, NULL);
	}
	for (group = 0; group < groups; group++)
	{
		snprintf(headings[which][group], sizeof(headings[which][group]), "%s \342\200\272 %s",
			kind == GOAT_BIND_KEY ? "KEYS" : "BUTTONS", kind == GOAT_BIND_KEY ? goat_key_groups[group] :
			pad_group_names[group]);
		goat_bind_add(tab, row, kind, 0, headings[which][group]);
		if (kind == GOAT_BIND_KEY)
		{
			for (index = 0; index < NUMBEROF(controls); index++)
			{
				if (controls[index].group == group)
					goat_bind_add(tab, row, kind, (short)(index + 1), NULL);
			}
		}
		else
		{
			for (index = 0; index < CONTROLLER_REMAP_ACTIONS; index++)
			{
				if (pad_action_groups[index] == group)
					goat_bind_add(tab, row, kind, (short)(index + 1), NULL);
			}
		}
	}
	goat_bind_add(tab, row, kind, 0, kind == GOAT_BIND_KEY ? "ALL KEYS" : "ALL BUTTONS");
	goat_bind_add(tab, row, (short)(kind == GOAT_BIND_KEY ? GOAT_BIND_RESET_KEYS : GOAT_BIND_RESET_PAD), 1, NULL);
}

static boolean goat_bind_capturing(void)
{
	return goat_bind.capturing_kind != GOAT_BIND_NONE;
}

static void goat_pad_pending_name(short action, char *name, unsigned long size)
{
	snprintf(name, size, GOAT_PAD_PREFIX "%d.%d", goat_bind.port + 1, action);
}

/* whether a bind row has a change waiting (PLAYER's: any player's) */
static boolean goat_bind_edited(struct goat_row const *listed)
{
	char name[48];

	if (listed->bind_kind == GOAT_BIND_KEY)
		return settings_pending_find(controls[listed->bind - 1].setting) != NONE;
	if (listed->bind_kind == GOAT_BIND_PAD)
	{
		goat_pad_pending_name((short)(listed->bind - 1), name, sizeof(name));
		return settings_pending_find(name) != NONE;
	}
	if (listed->bind_kind == GOAT_BIND_PLAYER)
		return goat_bind_kind_pending(GOAT_BIND_PAD);
	return FALSE;
}

static void goat_bind_label(struct goat_row const *listed, char *text, unsigned long size)
{
	if (listed->bind_kind == GOAT_BIND_KEY)
		goat_wide_narrow(controls[listed->bind - 1].label, text, size);
	else if (listed->bind_kind == GOAT_BIND_PAD)
		goat_wide_narrow(pad_action_labels[listed->bind - 1], text, size);
	else if (listed->bind_kind == GOAT_BIND_PLAYER)
		snprintf(text, size, "PLAYER");
	else
		snprintf(text, size, "%s", listed->bind_kind == GOAT_BIND_RESET_KEYS ? "RESET ALL KEYS" : "RESET ALL BUTTONS");
}

/* a bind row's value as words (a key binding's both keys) */
static void goat_bind_words(struct goat_row const *listed, char *text, unsigned long size)
{
	unsigned char buttons[CONTROLLER_REMAP_ACTIONS];
	short action = (short)(listed->bind - 1);

	text[0] = 0;
	if (listed->bind_kind == GOAT_BIND_KEY)
	{
		char first[CONTROL_NAME_LENGTH], second[CONTROL_NAME_LENGTH];

		goat_key_slot(action, 0, first, sizeof(first));
		goat_key_slot(action, 1, second, sizeof(second));
		snprintf(text, size, "%s%s%s", first[0] ? first : second[0] ? second : "NONE",
			first[0] && second[0] ? ", " : "", first[0] ? second : "");
	}
	else if (listed->bind_kind == GOAT_BIND_PAD)
	{
		if (goat_bind.capturing_kind == GOAT_BIND_PAD && goat_bind.capturing == listed->bind)
			snprintf(text, size, "PRESS A BUTTON");
		else
		{
			goat_pad_layout(goat_bind.port, buttons);
			goat_pad_button_name(goat_bind.port, buttons[action], text, size);
		}
	}
	else if (listed->bind_kind == GOAT_BIND_PLAYER)
		snprintf(text, size, "P%d \302\267 %s", goat_bind.port + 1, goat_pad_layout(goat_bind.port, buttons) ?
			"CUSTOM" : "PROFILE'S");
}

/* a bind row's cells: a key binding's two keys side by side (the one left
and right choose marked on the row chosen), a button's and the player's
words, RESET ALL's none */
static void goat_bind_cell(struct goat_row const *listed, char const *column, int focused, struct menu_table_cell *cell)
{
	char text[96];

	if (!strcmp(column, "label"))
	{
		goat_bind_label(listed, text, sizeof(text));
		cell->edited = (short)goat_bind_edited(listed);
	}
	else if (!strcmp(column, "value"))
	{
		goat_bind_words(listed, text, sizeof(text));
		if (listed->bind_kind == GOAT_BIND_KEY)
		{
			short slot;

			cell->control = MENU_TABLE_CONTROL_SEGMENTS;
			cell->control_count = CONTROL_BINDINGS;
			cell->control_value = (short)(focused ? goat_bind.slot : NONE);
			for (slot = 0; slot < CONTROL_BINDINGS; slot++)
			{
				char shown[CONTROL_NAME_LENGTH];

				if (goat_bind.capturing_kind == GOAT_BIND_KEY && goat_bind.capturing == listed->bind &&
					controls_screen.capturing_slot == slot)
				{
					snprintf(shown, sizeof(shown), "PRESS");
				}
				else
				{
					goat_key_slot((short)(listed->bind - 1), slot, shown, sizeof(shown));
					if (!shown[0])
						snprintf(shown, sizeof(shown), "-");
				}
				halo_menus_utf16(shown, cell->choices[slot], MENU_TABLE_CHOICE_LENGTH);
			}
			/* (a key another action of its seat has too) */
			if (goat_key_clash((short)(listed->bind - 1), &slot) != NONE)
				halo_menus_utf16("CLASH", cell->badge, MENU_TABLE_BADGE_LENGTH);
		}
	}
	else
		return;
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
}

/* a bind change waiting as the changes' page (goat.changes) shows it: a key
binding's action and its keys, a button's player and action and its button
(FALSE: not a bind change) */
static boolean goat_bind_pending_text(char const *name, char *label, unsigned long label_size,
	char *value, unsigned long value_size)
{
	unsigned char buttons[CONTROLLER_REMAP_ACTIONS];
	char action_label[64];
	short index, port, action;

	for (index = 0; index < NUMBEROF(controls); index++)
	{
		if (controls[index].setting && !strcmp(controls[index].setting, name))
		{
			struct goat_row listed;

			memset(&listed, 0, sizeof(listed));
			listed.bind_kind = GOAT_BIND_KEY;
			listed.bind = (short)(index + 1);
			goat_bind_label(&listed, label, label_size);
			goat_bind_words(&listed, value, value_size);
			return TRUE;
		}
	}
	if (!goat_pad_name(name, &port, &action))
		return FALSE;
	goat_wide_narrow(pad_action_labels[action], action_label, sizeof(action_label));
	snprintf(label, label_size, "P%d %s", port + 1, action_label);
	goat_pad_layout(port, buttons);
	goat_pad_button_name(port, buttons[action], value, value_size);
	return TRUE;
}

/* the whole seconds left before the key or button being taken is given up
on (GOAT_BIND_CAPTURE_MILLISECONDS) */
static int goat_bind_capture_left(void)
{
	unsigned long waited = system_milliseconds() - goat_bind.began;

	if (waited >= GOAT_BIND_CAPTURE_MILLISECONDS)
		return 0;
	return (int)((GOAT_BIND_CAPTURE_MILLISECONDS - waited + 999) / 1000);
}

/* a key binding's or a pad action's default, in its row's words ("" for
the other rows) */
static void goat_bind_default(struct goat_row const *listed, char *text, unsigned long size)
{
	text[0] = 0;
	if (listed->bind_kind == GOAT_BIND_KEY)
	{
		char fallback[128], normal[2 * CONTROL_NAME_LENGTH + 4];

		if (!config_default(controls[listed->bind - 1].setting, fallback, sizeof(fallback)))
			fallback[0] = 0;
		goat_key_normal((short)(listed->bind - 1), fallback, normal, sizeof(normal));
		snprintf(text, size, "%s", normal[0] ? normal : "NONE");
	}
	else if (listed->bind_kind == GOAT_BIND_PAD)
	{
		unsigned char buttons[CONTROLLER_REMAP_ACTIONS];

		controller_remap_profile(goat_bind.port, buttons);
		goat_pad_button_name(goat_bind.port, buttons[listed->bind - 1], text, size);
	}
}

/* a bind row's goat.title, goat.help and goat.edited (TRUE: one of
theirs, value its words) */
static boolean goat_bind_value(struct goat_row const *listed, char const *name, char *value, unsigned long size)
{
	char words[96], fallback[96], taken[112];
	short slot = 0, other;

	if (!listed || listed->bind_kind == GOAT_BIND_NONE)
		return FALSE;
	if (!strcmp(name, "goat.title"))
		goat_bind_label(listed, value, size);
	else if (!strcmp(name, "goat.edited"))
	{
		if (goat_bind_edited(listed) && listed->bind_kind != GOAT_BIND_PLAYER)
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.help"))
	{
		boolean refused = controls_screen.refused_time &&
			system_milliseconds() - controls_screen.refused_time < CONTROL_REFUSED_MILLISECONDS;

		goat_bind_words(listed, words, sizeof(words));
		goat_bind_default(listed, fallback, sizeof(fallback));
		/* (a key just taken off another action, a while) */
		taken[0] = 0;
		if (goat_bind.taken[0] && system_milliseconds() - goat_bind.taken_time < CONTROL_REFUSED_MILLISECONDS)
			snprintf(taken, sizeof(taken), "%s.\n\n", goat_bind.taken);
		if (listed->bind_kind == GOAT_BIND_KEY && goat_bind.capturing_kind == GOAT_BIND_KEY)
			snprintf(value, size, "Press a key or a mouse button, or turn the wheel. Escape cancels; Delete leaves "
				"it without one. Nothing changes in %d s.", goat_bind_capture_left());
		else if (listed->bind_kind == GOAT_BIND_KEY && refused)
			snprintf(value, size, "%s", control_help[2]);
		else if (listed->bind_kind == GOAT_BIND_KEY)
		{
			char clash[192], key[CONTROL_NAME_LENGTH + 8], label[64];

			clash[0] = 0;
			if ((other = goat_key_clash((short)(listed->bind - 1), &slot)) != NONE)
			{
				goat_key_slot((short)(listed->bind - 1), slot, key, sizeof(key));
				goat_wide_narrow(controls[other].label, label, sizeof(label));
				snprintf(clash, sizeof(clash), "CLASH: %s is also %s's, under %s, and presses both. Put another "
					"key on one of them to part them.\n\n", key, label, goat_key_groups[controls[other].group]);
			}
			snprintf(value, size, "%s%sKeys: %s. Default: %s.\n\nPress A, Enter or click a key to take the next key "
				"pressed in its place; left and right choose which of the two. A key put here leaves any other "
				"action it was on.", taken, clash, words, fallback);
		}
		else if (listed->bind_kind == GOAT_BIND_PAD && goat_bind.capturing_kind == GOAT_BIND_PAD)
			snprintf(value, size, "Let go, then press the button for it on player %d's controller. Start or Escape "
				"cancels; Delete leaves it unbound. Nothing changes in %d s.", goat_bind.port + 1,
				goat_bind_capture_left());
		else if (listed->bind_kind == GOAT_BIND_PAD && goat_bind.proposed == listed->bind - 1)
		{
			char conflict[48], button[48];

			goat_wide_narrow(pad_action_labels[goat_bind.proposed_conflict], conflict, sizeof(conflict));
			goat_pad_button_name(goat_bind.port, goat_bind.proposed_button, button, sizeof(button));
			snprintf(value, size, "%s already uses %s. Press A or Enter to put it here, leaving %s unbound; B or "
				"Escape keeps both as they were.", conflict, button, conflict);
		}
		else if (listed->bind_kind == GOAT_BIND_PAD)
			snprintf(value, size, "Player %d's button for it: %s. Default: %s.\n\nA takes the next button pressed on "
				"their controller; left and right step through the buttons.%s", goat_bind.port + 1, words, fallback,
				goat_pad_connected(goat_bind.port) ? "" : " No controller is connected for this player.");
		else if (listed->bind_kind == GOAT_BIND_PLAYER)
		{
			struct controller_device device;

			controller_device_get(goat_bind.port, &device);
			snprintf(value, size, "Whose buttons to edit: left, right or A choose. Each player's layout is kept "
				"apart, and named for the controller they play with: %s. APPLY saves every player's.",
				device.name[0] ? device.name : "none connected");
		}
		else if (listed->bind_kind == GOAT_BIND_RESET_KEYS)
			snprintf(value, size, "Puts every key back to its default, as changes waiting. APPLY saves them; X on a "
				"row lets go of its change.");
		else
			snprintf(value, size, "Puts player %d's buttons back to their profile's layout, as changes waiting. "
				"APPLY saves them; X on a row lets go of its change.", goat_bind.port + 1);
	}
	else
		return FALSE;
	return TRUE;
}

/* a key or a button taken for a row (A, Enter, a click) */
static void goat_bind_capture_begin(struct goat_row const *listed)
{
	if (listed->bind_kind == GOAT_BIND_KEY)
	{
		goat_keys_load();
		controls_screen.refused_time = 0;
		controls_screen.capturing_control = (short)(listed->bind - 1);
		controls_screen.capturing_slot = goat_bind.slot;
		platform_binding_capture_begin();
	}
	else
	{
		if (!goat_pad_connected(goat_bind.port))
		{
			ui_play_audio_feedback_sound(SOUND_ERROR);
			return;
		}
		controller_remap_capture_begin(goat_bind.port);
	}
	goat_bind.capturing_kind = listed->bind_kind;
	goat_bind.capturing = listed->bind;
	goat_bind.proposed = NONE;
	goat_bind.began = system_milliseconds();
	ui_play_audio_feedback_sound(SOUND_CURSOR);
}

static void goat_bind_capture_end(void)
{
	if (goat_bind.capturing_kind == GOAT_BIND_KEY)
	{
		platform_binding_capture_cancel();
		controls_screen.capturing_control = NONE;
	}
	else if (goat_bind.capturing_kind == GOAT_BIND_PAD)
		controller_remap_capture_end();
	goat_bind.capturing_kind = GOAT_BIND_NONE;
	goat_bind.capturing = NONE;
}

/* Settings opened afresh: nothing being taken nor asked */
static void goat_bind_reset(void)
{
	goat_bind_capture_end();
	goat_bind.proposed = NONE;
	goat_bind.slot = 0;
	goat_bind.taken[0] = 0;
	goat_bind.stored_known = FALSE;
}

/* each frame, the rows listed: the key or button being taken; a question let
go of as the focus leaves its row */
static void goat_bind_frame(void)
{
	struct goat_row const *chosen = goat_row_at(goat.chosen);

	/* (nothing pressed for long enough: given up on, unchanged) */
	if (goat_bind_capturing() && !goat_bind_capture_left())
	{
		goat_bind_capture_end();
		goat_bind.ended = system_milliseconds();
		platform_log("menus: GOAT settings: nothing pressed in %d s; the binding is unchanged",
			GOAT_BIND_CAPTURE_MILLISECONDS / 1000);
		ui_play_audio_feedback_sound(SOUND_BACK);
		return;
	}
	if (goat_bind.capturing_kind == GOAT_BIND_KEY)
	{
		control_capture_poll();
		if (controls_screen.capturing_control == NONE)
		{
			goat_keys_taken_notice((short)(goat_bind.capturing - 1), goat_bind.slot, goat_bind.taken,
				sizeof(goat_bind.taken));
			goat_keys_keep();
			if (goat_bind.taken[0])
			{
				goat_bind.taken_time = system_milliseconds();
				platform_log("menus: GOAT settings: %s", goat_bind.taken);
			}
			goat_bind.capturing_kind = GOAT_BIND_NONE;
			goat_bind.capturing = NONE;
			goat_bind.ended = system_milliseconds();
		}
	}
	else if (goat_bind.capturing_kind == GOAT_BIND_PAD)
	{
		int button = CONTROLLER_REMAP_UNBOUND;
		int result = controller_remap_capture_poll(&button);

		if (result)
		{
			short action = (short)(goat_bind.capturing - 1);

			goat_bind.capturing_kind = GOAT_BIND_NONE;
			goat_bind.capturing = NONE;
			goat_bind.ended = system_milliseconds();
			if (result == 1 || result == 2)
				goat_pad_propose(action, result == 2 ? CONTROLLER_REMAP_UNBOUND : button);
		}
	}
	if (goat_bind.proposed != NONE && (!chosen || chosen->bind_kind != GOAT_BIND_PAD ||
		chosen->bind - 1 != goat_bind.proposed))
	{
		goat_bind.proposed = NONE;
	}
}

/* an action while a key or a button is taken, or just after: taken by it
(TRUE); B while a button's question is asked: the question let go of */
static boolean goat_bind_busy(char const *name)
{
	if (goat_bind_capturing())
		return TRUE;
	if (goat_bind.ended && system_milliseconds() - goat_bind.ended < GOAT_BIND_SETTLE_MILLISECONDS)
		return TRUE;
	goat_bind.ended = 0;
	if (goat_bind.proposed != NONE && !strcmp(name, "goat cancel"))
	{
		goat_bind.proposed = NONE;
		ui_play_audio_feedback_sound(SOUND_BACK);
		return TRUE;
	}
	return FALSE;
}

/* a bind row's action (TRUE: done): X its change let go of, left and right
a key's slot, a button or the player stepped, A (and a click: goat pick) a
key or a button taken, RESET ALL's defaults */
static boolean goat_bind_action(struct goat_row const *listed, char const *name)
{
	short action = (short)(listed->bind - 1);
	short step = (short)(!strcmp(name, "goat left") ? -1 : 1);
	char pending_name[48];

	if (!strcmp(name, "goat reset"))
	{
		if (!goat_bind_edited(listed) || listed->bind_kind == GOAT_BIND_PLAYER)
			return FALSE;
		goat_bind.proposed = NONE;
		if (listed->bind_kind == GOAT_BIND_KEY)
			settings_pending_remove(controls[action].setting);
		else
		{
			goat_pad_pending_name(action, pending_name, sizeof(pending_name));
			settings_pending_remove(pending_name);
		}
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat left") || !strcmp(name, "goat right"))
	{
		if (listed->bind_kind == GOAT_BIND_KEY)
			goat_bind.slot = (short)(step < 0 ? 0 : CONTROL_BINDINGS - 1);
		else if (listed->bind_kind == GOAT_BIND_PLAYER)
		{
			goat_bind.port = (short)((goat_bind.port + step + 4) % 4);
			goat_bind.proposed = NONE;
		}
		else if (listed->bind_kind == GOAT_BIND_PAD)
		{
			/* (past the extra buttons the player's controller has not) */
			unsigned char buttons[CONTROLLER_REMAP_ACTIONS];
			struct controller_device device;
			int button;

			goat_pad_layout(goat_bind.port, buttons);
			controller_device_get(goat_bind.port, &device);
			button = goat_bind.proposed == action ? goat_bind.proposed_button : buttons[action];
			do
				button = controller_remap_cycle(button, step);
			while (button != CONTROLLER_REMAP_UNBOUND && button >= CONTROLLER_REMAP_PADDLE &&
				!(device.paddles & (1u << (button - CONTROLLER_REMAP_PADDLE))));
			goat_bind.proposed = NONE;
			goat_pad_propose(action, button);
		}
		else
			return TRUE;
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (strcmp(name, "goat row") && strcmp(name, "goat pick"))
		return FALSE;
	if (listed->bind_kind == GOAT_BIND_RESET_KEYS)
	{
		goat_keys_defaults();
		platform_log("menus: GOAT settings: every key's default as changes waiting");
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (listed->bind_kind == GOAT_BIND_RESET_PAD)
	{
		goat_pad_defaults(goat_bind.port);
		platform_log("menus: GOAT settings: player %d's preset buttons as changes waiting", goat_bind.port + 1);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (listed->bind_kind == GOAT_BIND_PLAYER)
	{
		goat_bind.port = (short)((goat_bind.port + 1) % 4);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	/* (A on a button's question: the button put here, the other action's
	unbound) */
	if (listed->bind_kind == GOAT_BIND_PAD && goat_bind.proposed == action)
	{
		goat_pad_set(goat_bind.port, goat_bind.proposed_conflict, CONTROLLER_REMAP_UNBOUND);
		goat_pad_set(goat_bind.port, action, goat_bind.proposed_button);
		goat_bind.proposed = NONE;
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	/* (a click on one of a key binding's two keys: that one) */
	if (listed->bind_kind == GOAT_BIND_KEY && menu_table_control_pick >= 0)
		goat_bind.slot = (short)PIN((long)menu_table_control_pick * CONTROL_BINDINGS / 1000, 0, CONTROL_BINDINGS - 1);
	goat_bind_capture_begin(listed);
	return TRUE;
}
