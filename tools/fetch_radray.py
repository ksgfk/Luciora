#!/usr/bin/env python3
from fetch_source import fetch_source, resolve_proxy


if __name__ == "__main__":
    raise SystemExit(fetch_source("RadRay", "radray.lock.json"))
