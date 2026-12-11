#!/bin/sh
set -e
cd "$(dirname "$0")/../../scratch"
echo system_powerdown | socat - unix-connect:windows-11/windows-11-monitor.socket
