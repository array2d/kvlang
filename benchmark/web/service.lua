local headers = require "http.headers"
local server = require "http.server"

local function route(method, path, data)
    if path == "/health" then
        if method == "GET" or method == "HEAD" then
            return 200, "ok", "text/plain"
        end
        return 405, "method not allowed", "text/plain", "GET, HEAD"
    end
    if path == "/echo" then
        if method == "POST" then
            return 200, data, "application/octet-stream"
        end
        return 405, "method not allowed", "text/plain", "POST"
    end
    return 404, "not found", "text/plain"
end

local function handle(_, stream)
    local request = assert(stream:get_headers())
    local method = request:get(":method")
    local path = request:get(":path"):match("^[^?]*")
    local data = assert(stream:get_body_as_string())
    local status, body, contenttype, allowed = route(method, path, data)
    local response = headers.new()
    response:append(":status", tostring(status))
    response:append("content-type", contenttype)
    response:append("content-length", tostring(#body))
    if allowed then response:append("allow", allowed) end
    local complete = method == "HEAD" or #body == 0
    assert(stream:write_headers(response, complete))
    if not complete then assert(stream:write_chunk(body, true)) end
end

local service = assert(server.listen {
    host = "127.0.0.1",
    port = 0,
    tls = false,
    version = 1.1,
    onstream = handle,
})
assert(service:listen())
local _, address, port = service:localname()
io.write(address, " ", port, "\n")
io.flush()
assert(service:loop())
