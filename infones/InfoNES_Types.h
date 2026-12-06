/*===================================================================*/
/*                                                                   */
/*  InfoNES_Types.h : Type definitions for InfoNES                   */
/*                                                                   */
/*  2000/5/4    InfoNES Project ( based on pNesX )                   */
/*                                                                   */
/*===================================================================*/

#ifndef InfoNES_TYPES_H_INCLUDED
#define InfoNES_TYPES_H_INCLUDED

/*-------------------------------------------------------------------*/
/*  Type definition                                                  */
/*-------------------------------------------------------------------*/
#ifndef DWORD
typedef unsigned long  DWORD;
#endif /* !DWORD */

#ifndef WORD
typedef unsigned short WORD;
#endif /* !WORD */

#ifndef BYTE
typedef unsigned char  BYTE;
#endif /* !BYTE */

/*-------------------------------------------------------------------*/
/*  NULL definition                                                  */
/*-------------------------------------------------------------------*/
#ifndef NULL
#define NULL  0
#endif /* !NULL */

/* The universal background colour is marked so that sprites behind the
 * background show through it. PicoSystem (ggggbbbbaaaarrrr): alpha bits
 * cleared. ST7735 port (palette indices): bit 15 cleared, set on every other
 * colour. */
#ifdef NES_BG_FLAG_BIT15
#define NES_MARK_BG(c) ((WORD)((c) & 0x7FFF))
#define NES_IS_BG(c) (!((c) & 0x8000))
#define NES_UNMARK_BG(c) ((WORD)((c) | 0x8000))
#else
#define NES_MARK_BG(c) ((WORD)((c) & 0xFF0F))
#define NES_IS_BG(c) (!((c) & 0xF0))
#define NES_UNMARK_BG(c) ((WORD)((c) | 0xF0))
#endif

#endif /* !InfoNES_TYPES_H_INCLUDED */
