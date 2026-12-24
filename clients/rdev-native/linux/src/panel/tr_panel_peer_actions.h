#pragma once

#include "tr_panel_internal.h"
#include "tr_json.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>


void tr_panel_action_peer_click(tr_wl_panel_t *p, int idx);
