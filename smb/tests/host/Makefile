CFLAGS ?= -std=c99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined
S = ../../src
CORE = $S/smb_wire.c $S/smb_err.c $S/crypto/md4.c $S/crypto/md5.c $S/crypto/hmac_md5.c
CRYPTO2 = $S/crypto/sha256.c $S/crypto/aes_cmac.c
NTLM = $S/auth/ntlmssp.c
SMB2 = $S/smb2/smb2.c $(CRYPTO2)
SMB2F = $S/smb2/smb2_file.c $(SMB2)
CONN = $S/smb1/smb1_conn.c $S/smb_conn.c $S/auth/ntlmssp.c $(SMB2F)

test: test_core test_ntlm test_crypto2 test_smb2 test_smb2_file test_conn
	./test_core
	./test_ntlm
	./test_crypto2
	./test_smb2
	./test_smb2_file
	./test_conn
test_core: test_core.c $(CORE)
	$(CC) $(CFLAGS) -o $@ test_core.c $(CORE)
test_ntlm: test_ntlm.c $(CORE) $(NTLM)
	$(CC) $(CFLAGS) -o $@ test_ntlm.c $(CORE) $(NTLM)
test_crypto2: test_crypto2.c $(CRYPTO2)
	$(CC) $(CFLAGS) -D_CRT_SECURE_NO_WARNINGS -o $@ test_crypto2.c $(CRYPTO2)
test_smb2: test_smb2.c $(CORE) $(SMB2)
	$(CC) $(CFLAGS) -o $@ test_smb2.c $(CORE) $(SMB2)
test_smb2_file: test_smb2_file.c $(CORE) $(SMB2F)
	$(CC) $(CFLAGS) -o $@ test_smb2_file.c $(CORE) $(SMB2F)

test_conn: test_conn.c $(CORE) $(CONN)
	$(CC) $(CFLAGS) -o $@ test_conn.c $(CORE) $(CONN)

clean:
	rm -f test_core test_ntlm test_crypto2 test_smb2 test_smb2_file test_conn
