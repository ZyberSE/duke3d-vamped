// Base services interface declaration, private-facing
// for the Build Engine
// by Jonathon Fowler (jf@jonof.id.au)

#ifndef __baselayer_priv_h__
#define __baselayer_priv_h__

extern char modechange;
extern char videomodereset;

int baselayer_init(void);

int initsystem(void);
void uninitsystem(void);

#endif // __baselayer_priv_h__
