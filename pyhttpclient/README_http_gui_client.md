# LSM Engine HTTP GUI Client (Python)

This is a small Python GUI application that talks to the LSM Engine HTTP server
(exposed by the `HttpServerApp` binary). It lets you:

- Configure the base URL (default: `http://localhost:8080/v1/lsmdb`).
- Check server health.
- Put a single key/value pair into the default KV table.
- Get a key/value and view it in a tabular tree view.
- See the time taken by each API call in the status bar.

## Prerequisites

- Python 3.9+ installed (system Python on macOS is usually fine).
- `requests` Python package.

Install `requests`:

```bash
pip install requests
```

## Running the HTTP server

From the C++ project root:

```bash
cmake -S . -B cmake-build-debug
cmake --build cmake-build-debug --target HttpServerApp -j4
./cmake-build-debug/HttpServerApp
```

This starts the HTTP server on `localhost:8080` with base path `/v1/lsmdb`.

## Running the Python GUI client

In another terminal, from the project root:

```bash
cd tools
python lsm_http_gui_client.py
```

You should see a window titled **"LSM Engine HTTP Client"**.

- The **Base URL** should already be `http://localhost:8080/v1/lsmdb`.
- Click **Health** to verify the server is reachable.
- Enter a key and value, click **Put KV** to write.
- Enter a key and click **Get KV** to read; the result appears in the table,
  and the status bar shows HTTP status code and time in milliseconds.

## Extending

This client is intentionally simple; you can extend it to cover more APIs:

- Add buttons and dialogs for:
  - Listing databases and tables.
  - Creating databases/tables.
  - Row-level JSON operations.
  - Range scans, queries, compaction, etc.
- Use additional `Treeview` widgets or tabs for different entity types.
- Add a panel that shows the raw JSON request/response for debugging.

The main entry point is `LSMHttpClientGUI` in `lsm_http_gui_client.py`.

