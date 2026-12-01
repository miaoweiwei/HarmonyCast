#!/bin/sh
exec python3 "$(dirname "$0")/hc_session.py" capture "$@"
