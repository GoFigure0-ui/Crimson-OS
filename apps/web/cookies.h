/* cookies.h — the Browser's cookies (Edition 8 V8): what lets a site keep
   you signed in.

   Kept as the sites ask (expiry, domain, path, secure), with Crimson OS's
   own limits:
     - only the page's own site gets its cookies; cookies from other sites
       on the page (adverts, trackers) are never kept;
     - you can turn cookies off, block a site, or forget one or all;
     - ones meant to last are saved in /private/browser/cookies, which only
       the Browser can open (the kernel enforces it). */
#ifndef COOKIES_H
#define COOKIES_H

struct web_url;

void cookies_load(void);
void cookies_save(void);                       /* (only if something changed) */
void cookies_out(const struct web_url *u, int first_party, char *hdr, int max);
void cookies_in(const struct web_url *u, const char *set_cookie);

extern int cookies_enabled;                    /* 0 = none kept or sent */

/* For the Browser's cookies page: the sites, and how many each has. */
int  cookies_sites(char (*site)[64], int *count, int max);
void cookies_forget(const char *site);         /* 0 = all of them */
int  cookies_blocked(const char *site);
void cookies_block(const char *site, int block);

#endif
