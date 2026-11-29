#!/bin/bash
# Double-click this after Stellaris and Steam are quit.
cd "$(dirname "$0")"
/usr/bin/python3 mac/install.py --uninstall "$@"
status=$?
echo
read -r -p "Press Return to close." _
exit $status
