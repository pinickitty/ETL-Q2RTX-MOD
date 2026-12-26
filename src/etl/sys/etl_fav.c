/*
 * etl_fav.c - the host's servers in ET's own server browser (Favourites), and
 * their join password given only to them.
 *
 * The host (q2rtx's src/client/etl.c, etl_favorites / etl_password_file) sends
 * one console command after the engine started:
 *
 *     ete_favorites "<host:port> <host:port> ..." "<password file>"
 *
 * - Each address goes into ET's favourites through ET's own LAN_AddServer
 *   (AS_FAVORITES): the in-memory list the browser shows, and, with a profile and
 *   its database (db_mode 1/2), the profile's rows in etl.db (DB_InsertFavorite
 *   stores an address once per profile). Done again whenever cl_profile changes
 *   (a first start creates its profile in the menu), so every profile gets them,
 *   and whenever one is missing from the in-memory list (ET's menu reloads it
 *   from the database / favcache.json at each start of the menu; DELETE FAVS).
 *   No duplicates: LAN_AddServer and DB_InsertFavorite both skip an address
 *   already there. Addresses no longer listed are left in the favourites.
 * - The password file's first line is read here (never sent as console text,
 *   never printed). While ET connects (CA_CONNECTING / CA_CHALLENGING - before
 *   its "connect" packet carries the userinfo) to one of the listed addresses,
 *   ET's "password" cvar (CVAR_USERINFO, not archived) is set to it; connecting
 *   anywhere else, a password equal to it is cleared, so it never reaches
 *   another server. Checked before and after every Com_Frame: the challenge
 *   answer cannot arrive in the frame that sent getchallenge.
 */

#include <stdio.h>
#include <string.h>

#include "../client/client.h"   /* ET: Legacy src/client (through src/sys on the include path): cls, clc */

int LAN_AddServer(int source, const char *name, const char *address);   /* client/cl_ui.c */

#define ETE_FAV_MAX 16

static struct
{
	int      count;
	char     text[ETE_FAV_MAX][64];     /* as given (shown until the browser's first answer) */
	netadr_t adr[ETE_FAV_MAX];
	char     password[MAX_CVAR_VALUE_STRING];
	qboolean applied;                   /* added for profile[] */
	char     profile[MAX_QPATH];
} ete_fav;

static void ETE_FavReadPassword(const char *path)
{
	FILE   *f;
	size_t n;

	ete_fav.password[0] = '\0';
	if (!path || !path[0])
	{
		return;
	}
	f = fopen(path, "rb");
	if (!f)
	{
		Com_Printf("ete_favorites: cannot read the password file\n");
		return;
	}
	n = fread(ete_fav.password, 1, sizeof(ete_fav.password) - 1, f);
	fclose(f);
	ete_fav.password[n] = '\0';
	/* its first line, without the line end or trailing blanks */
	ete_fav.password[strcspn(ete_fav.password, "\r\n")] = '\0';
	n = strlen(ete_fav.password);
	while (n && (ete_fav.password[n - 1] == ' ' || ete_fav.password[n - 1] == '\t'))
	{
		ete_fav.password[--n] = '\0';
	}
	/* a quote or ; cannot go into userinfo */
	if (strpbrk(ete_fav.password, "\"\\;"))
	{
		Com_Printf("ete_favorites: the password has a character ET's userinfo cannot carry: not used\n");
		ete_fav.password[0] = '\0';
	}
}

static void ETE_Favorites_f(void)
{
	char list[MAX_STRING_CHARS];
	char *p, *tok;

	if (Cmd_Argc() < 2)
	{
		Com_Printf("usage: ete_favorites \"<host:port> ...\" [\"<password file>\"]\n");
		return;
	}
	Q_strncpyz(list, Cmd_Argv(1), sizeof(list));
	ete_fav.count = 0;
	for (p = list; ; p = NULL)
	{
		tok = strtok(p, " ,\t");
		if (!tok)
		{
			break;
		}
		if (ete_fav.count >= ETE_FAV_MAX)
		{
			Com_Printf("ete_favorites: more than %d servers - the rest left out\n", ETE_FAV_MAX);
			break;
		}
		if (strlen(tok) >= sizeof(ete_fav.text[0]) || !NET_StringToAdr(tok, &ete_fav.adr[ete_fav.count], NA_UNSPEC)
		    || NET_IsLocalAddress(&ete_fav.adr[ete_fav.count]))
		{
			Com_Printf("ete_favorites: '%s' is not a server address - left out\n", tok);
			continue;
		}
		if (ete_fav.adr[ete_fav.count].port == 0)
		{
			ete_fav.adr[ete_fav.count].port = BigShort(PORT_SERVER);
		}
		/* ET's own spelling of it, what its browser and database compare */
		Q_strncpyz(ete_fav.text[ete_fav.count], NET_AdrToString(&ete_fav.adr[ete_fav.count]), sizeof(ete_fav.text[0]));
		ete_fav.count++;
	}
	ETE_FavReadPassword(Cmd_Argc() > 2 ? Cmd_Argv(2) : "");
	ete_fav.applied = qfalse;
	Com_Printf("ete_favorites: %d server(s)%s\n", ete_fav.count,
	           ete_fav.password[0] ? ", their join password from the file" : "");
}

void ETE_FavInit(void)
{
	Cmd_AddCommand("ete_favorites", ETE_Favorites_f, "the host's servers in ET's Favourites, their password given only to them");
}

static qboolean ETE_FavListed(const netadr_t *adr)
{
	int i;

	for (i = 0; i < ete_fav.count; i++)
	{
		if (NET_CompareAdr(&ete_fav.adr[i], adr))
		{
			return qtrue;
		}
	}
	return qfalse;
}

void ETE_FavFrame(void)
{
	const char *profile;
	int        i;

	if (!ete_fav.count && !ete_fav.password[0])
	{
		return;
	}

	/* added again when the profile changed, or when the list lost one: ET's UI
	   reloads the favourites from the profile's database (or favcache.json
	   without a profile) at every start of its menu (LAN_LoadCachedServers) */
	profile = Cvar_VariableString("cl_profile");
	if (ete_fav.count)
	{
		int added = 0;

		if (!ete_fav.applied || strcmp(profile, ete_fav.profile))
		{
			ete_fav.applied = qfalse;
			Q_strncpyz(ete_fav.profile, profile, sizeof(ete_fav.profile));
		}
		for (i = 0; i < ete_fav.count; i++)
		{
			int j;

			if (ete_fav.applied)
			{
				for (j = 0; j < cls.numfavoriteservers; j++)
				{
					if (NET_CompareAdr(&cls.favoriteServers[j].adr, &ete_fav.adr[i]))
					{
						break;
					}
				}
				/* (a full list: not tried again every frame) */
				if (j < cls.numfavoriteservers || cls.numfavoriteservers >= MAX_FAVOURITE_SERVERS - 1)
				{
					continue;
				}
			}
			if (LAN_AddServer(AS_FAVORITES, ete_fav.text[i], ete_fav.text[i]) == 1)
			{
				/* a fresh row: LAN_AddServer keeps the slot's old map, players and
				   ping (a server deleted from the list before), shown as this one's */
				serverInfo_t *sv = &cls.favoriteServers[cls.numfavoriteservers - 1];

				if (NET_CompareAdr(&sv->adr, &ete_fav.adr[i]))
				{
					CL_InitServerInfo(sv, &ete_fav.adr[i]);
					Q_strncpyz(sv->hostName, ete_fav.text[i], sizeof(sv->hostName));
					sv->visible = qtrue;
				}
				added++;
			}
		}
		if (!ete_fav.applied || added)
		{
			Com_Printf("ete_favorites: %d added to the favourites of profile '%s'\n", added, profile);
		}
		ete_fav.applied = qtrue;
	}

	if (ete_fav.password[0] && (cls.state == CA_CONNECTING || cls.state == CA_CHALLENGING))
	{
		const char *now = Cvar_VariableString("password");

		if (ETE_FavListed(&clc.serverAddress))
		{
			if (strcmp(now, ete_fav.password))
			{
				Cvar_Set("password", ete_fav.password);
				Com_Printf("ete_favorites: joining %s: its password given\n", NET_AdrToString(&clc.serverAddress));
			}
		}
		else if (!strcmp(now, ete_fav.password))
		{
			Cvar_Set("password", "");
			Com_Printf("ete_favorites: joining %s (not listed): the listed servers' password taken away\n",
			           NET_AdrToString(&clc.serverAddress));
		}
	}
}
