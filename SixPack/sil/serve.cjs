"use strict";

const http = require("node:http");
const fs = require("node:fs/promises");
const path = require("node:path");

const host = "127.0.0.1";
const port = 8080;
const mime = { ".html": "text/html", ".css": "text/css", ".js": "text/javascript" };

http.createServer(async (request, response) => {
  const name = request.url === "/" ? "/index.html" : request.url;
  if (request.method !== "GET" || !/^\/(index\.html|styles\.css|src\/[a-z-]+\.js)$/.test(name)) {
    response.writeHead(404).end();
    return;
  }
  try {
    const body = await fs.readFile(path.join(__dirname, name));
    response.writeHead(200, {
      "Content-Type": `${mime[path.extname(name)]}; charset=utf-8`,
      "Cache-Control": "no-store"
    }).end(body);
  } catch (error) {
    response.writeHead(error.code === "ENOENT" ? 404 : 500).end();
  }
}).on("error", error => {
  console.error(`No se pudo iniciar SixPack en http://${host}:${port}/. ${error.message}`);
  process.exitCode = 1;
}).listen(port, host, () => {
  console.log(`Abre http://${host}:${port}/ en Chrome o Edge de escritorio.`);
});
