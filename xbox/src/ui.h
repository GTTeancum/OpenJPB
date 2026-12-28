#ifndef OPENJPB_XBOX_UI_H
#define OPENJPB_XBOX_UI_H

int jpb_XboxUiInit(void);
int jpb_XboxUiLoadGameplay(void);
void jpb_XboxUiRememberLoadScreen(int level);
int jpb_XboxUiLoadLoadScreen(void);
void jpb_XboxUiFreeLoadScreen(void);
int jpb_XboxUiTakeMovie(unsigned *movie, int *flags);
int jpb_XboxUiMoviesPending(void);

#endif
