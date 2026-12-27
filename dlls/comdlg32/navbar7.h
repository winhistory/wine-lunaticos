/*
 * win4wine: the item dialog's Windows 7 navigation bar (navbar7.c)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef __WINE_COMDLG32_NAVBAR7_H
#define __WINE_COMDLG32_NAVBAR7_H

HWND navbar7_create(HWND parent, UINT id, IExplorerBrowser *browser);
int navbar7_height(HWND parent);
void navbar7_set_folder(HWND hwnd, PCIDLIST_ABSOLUTE pidl);
void navbar7_reload_theme(HWND hwnd);
HFONT navbar7_message_font(UINT dpi);

#endif
