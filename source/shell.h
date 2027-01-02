// Portable Desktop - what Windows and other apps offer for files: the entries of their menus, and files as something to drag.
#pragma once
#include "glass.h"
#include <objidl.h>

enum { SHELL_FIRST = 0x10000, SHELL_ALL = 0x1FFFF };  // ids of these entries; SHELL_ALL = the menu as Windows shows it
// The menu is made in a process of its own: an app that hangs or crashes there does not hold up anything here.
int shellServe();                        // that process: this exe with --menus
struct ShellMenu;
ShellMenu* shellAsk(const std::vector<wstr>& what, const wstr& folder, bool all);  // what is empty = the folder itself. all = Shift is held: also the rare entries
const std::vector<MenuItem>* shellItems(ShellMenu*, DWORD wait);  // 0 = not in time. They are there until shellEnd()
HANDLE shellNews(ShellMenu*);            // signalled when they are there
void shellEnd(ShellMenu*, int id, POINT at);  // the choice, 0 = none. Always the last call
IDataObject* shellData(const std::vector<wstr>& what);  // as Windows Explorer hands them over
bool shellDrop(const wstr& folder, IDataObject*, DWORD keys, POINT at, DWORD allowed);  // things that are no files yet: the folder of Windows knows what to do
