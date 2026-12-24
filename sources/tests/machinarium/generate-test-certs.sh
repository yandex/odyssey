#!/bin/env bash

set -eux

openssl genrsa -out ca.key 2048
openssl req -new -key ca.key -out ca.csr -nodes -subj "/CN=odyssey-test-cn"
openssl x509 -req -days 365 -in ca.csr -signkey ca.key -out ca.crt

openssl genrsa -out server.key 2048
openssl req -new -key server.key -out server.csr -nodes -subj "/CN=localhost"
openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -out server.crt -days 365

openssl genrsa -out client.key 2048
openssl req -new -key client.key -out client.csr -nodes -subj "/CN=localhost"
openssl x509 -req -in client.csr -CA ca.crt -CAkey ca.key -CAcreateserial -out client.crt -days 365

openssl genrsa -out ca-spiffe.key 2048
openssl req -new -key ca-spiffe.key -out ca-spiffe.csr -nodes -subj "/CN=odyssey-test-spiffe-cn"
printf "basicConstraints=critical,CA:TRUE" > ca-spiffe.ext
openssl x509 -req -days 365 -in ca-spiffe.csr -signkey ca-spiffe.key -out ca-spiffe.crt -extfile ca-spiffe.ext

printf "subjectAltName=URI:spiffe://odyssey-test/ns/test/sa/spiffe" > client-spiffe.ext
openssl req -new -key client.key -out client-spiffe.csr -nodes -subj "/"
openssl x509 -req -in client-spiffe.csr -CA ca-spiffe.crt -CAkey ca-spiffe.key -CAcreateserial -out client-spiffe.crt -days 365 -extfile client-spiffe.ext

printf "subjectAltName=URI:spiffe://odyssey-test/ns/test/sa/spiffe-a,URI:spiffe://odyssey-test/ns/test/sa/spiffe-b" > client-2uri.ext
openssl req -new -key client.key -out client-2uri.csr -nodes -subj "/"
openssl x509 -req -in client-2uri.csr -CA ca-spiffe.crt -CAkey ca-spiffe.key -CAcreateserial -out client-2uri.crt -days 365 -extfile client-2uri.ext

printf "subjectAltName=URI:spiffe://odyssey-test/ns/test/sa/spiffe,DNS:localhost" > client-uri-dns.ext
openssl req -new -key client.key -out client-uri-dns.csr -nodes -subj "/"
openssl x509 -req -in client-uri-dns.csr -CA ca-spiffe.crt -CAkey ca-spiffe.key -CAcreateserial -out client-uri-dns.crt -days 365 -extfile client-uri-dns.ext

openssl req -new -key client.key -out client-nosan.csr -nodes -subj "/"
openssl x509 -req -in client-nosan.csr -CA ca-spiffe.crt -CAkey ca-spiffe.key -CAcreateserial -out client-nosan.crt -days 365

rm ca.key ca.csr ca.srl
rm ca-spiffe.key ca-spiffe.csr ca-spiffe.srl ca-spiffe.ext
rm server.csr
rm client.csr
rm client-spiffe.csr client-spiffe.ext
rm client-2uri.csr client-2uri.ext
rm client-uri-dns.csr client-uri-dns.ext
rm client-nosan.csr
