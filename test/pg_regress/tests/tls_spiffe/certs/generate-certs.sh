#!/bin/env bash

set -eux

days=3650

openssl genrsa -out root.key 2048
openssl req -new -key root.key -out root.csr -nodes -subj "/CN=odyssey-regress-cn"
printf "basicConstraints=critical,CA:TRUE" > root.ext
openssl x509 -req -days $days -in root.csr -signkey root.key -out root.crt -extfile root.ext

openssl genrsa -out server.key 2048
openssl req -new -key server.key -out server.csr -nodes -subj "/CN=localhost"
printf "subjectAltName=DNS:localhost,IP:127.0.0.1" > server.ext
openssl x509 -req -days $days -in server.csr -CA root.crt -CAkey root.key -CAcreateserial -out server.crt -extfile server.ext

openssl genrsa -out client.key 2048

printf "subjectAltName=URI:spiffe://regress-test/ns/test/sa/good" > spiffe-good.ext
openssl req -new -key client.key -out spiffe-good.csr -nodes -subj "/"
openssl x509 -req -days $days -in spiffe-good.csr -CA root.crt -CAkey root.key -CAcreateserial -out spiffe-good.crt -extfile spiffe-good.ext

printf "subjectAltName=URI:spiffe://regress-test/ns/test/sa/wrong" > spiffe-wrong.ext
openssl req -new -key client.key -out spiffe-wrong.csr -nodes -subj "/"
openssl x509 -req -days $days -in spiffe-wrong.csr -CA root.crt -CAkey root.key -CAcreateserial -out spiffe-wrong.crt -extfile spiffe-wrong.ext

printf "subjectAltName=URI:spiffe://regress-test/ns/test/sa/good,URI:spiffe://regress-test/ns/test/sa/wrong" > spiffe-2uri.ext
openssl req -new -key client.key -out spiffe-2uri.csr -nodes -subj "/"
openssl x509 -req -days $days -in spiffe-2uri.csr -CA root.crt -CAkey root.key -CAcreateserial -out spiffe-2uri.crt -extfile spiffe-2uri.ext

openssl req -new -key client.key -out legacy.csr -nodes -subj "/CN=legacy-cn"
openssl x509 -req -days $days -in legacy.csr -CA root.crt -CAkey root.key -CAcreateserial -out legacy.crt

rm root.key root.csr root.ext root.srl
rm server.csr server.ext
rm spiffe-good.csr spiffe-good.ext
rm spiffe-wrong.csr spiffe-wrong.ext
rm spiffe-2uri.csr spiffe-2uri.ext
rm legacy.csr
