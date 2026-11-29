#!/bin/bash
# Double-click this after Stellaris is closed.
cd "$(dirname "$0")"
/usr/bin/python3 mac/install.py "$@"
status=$?
echo
read -r -p "Press Return to close." _
exit $status
