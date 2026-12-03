// The device connects directly to the Tencent Cloud host over TLS/WSS.
// The CA is public and pinned in firmware; Wi-Fi credentials and device tokens
// remain in NVS and are never compiled into the image.
#define C152_BRIDGE_HOST "120.53.91.20"
#define C152_BRIDGE_PORT 443
#define C152_BRIDGE_PATH "/c152/v1/stream"
#define C152_DEVICE_ID "c152-main"

// Project-specific trust root for the server certificate's IP SAN.
// The matching private CA key remains on the server and is not part of this repo.
static const char C152_TLS_CA_CERT[] = R"PEM(-----BEGIN CERTIFICATE-----
MIIEOzCCAqOgAwIBAgIUMOpbU5NeQevyyrtCauoK1TyeR1AwDQYJKoZIhvcNAQEL
BQAwJTEjMCEGA1UEAwwaQzE1MiBXU1MgRGV2aWNlIFRydXN0IFJvb3QwHhcNMjYx
MjAyMTMyMDM4WhcNMzYxMTI5MTMyMDM4WjAlMSMwIQYDVQQDDBpDMTUyIFdTUyBE
ZXZpY2UgVHJ1c3QgUm9vdDCCAaIwDQYJKoZIhvcNAQEBBQADggGPADCCAYoCggGB
AMdJd6jRDlaKAeDUAU0xvIDrqbymLklFFBvpTq6wGiOlU9QQZDDseJb0PcXveLCT
UwhKE4wyHOtRJYu9DnjzKejFIQXDeUsDNrURo8HcTyvPqAgkcM118tuS63u3VoKo
FLfvBaEtegAHftTI/B+yVxaQ+tTfM7wphGZ4t+j11JFyVxT2N/W8L2bqT4QDq1Lp
JqAzoaJCAoV2AZH43S7olWWJN1Shm1G/C1tyHkB3xFbOf92GYOnNCPkLMeabRSHe
FEouXr3tJLaBuE7ipS6GMOk3uqSBgYsze3RS6QCy7iUGBQjmZqnJZdNoECnpmIgS
kV24XWaUiZX4R+60FzXNhsD1EpqFdb+SvIP45UqmtIJNT7O8D3VtLlEK8XTcETt6
n6t2k6jjE109yDe+oNO6gsWt5jBIdPQRnLWFYwcniLewjoAvN1j6qqAQBz3kANqP
QSlHAhH4hc/1IERvOqHp72M9jWWJShWc5srf1qoXjQseniwmKQyUPIHkBIwIYLUT
PwIDAQABo2MwYTAfBgNVHSMEGDAWgBRWca5jA7RJ/RfKgZ+DYboVY81HODAPBgNV
HRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBBjAdBgNVHQ4EFgQUVnGuYwO0Sf0X
yoGfg2G6FWPNRzgwDQYJKoZIhvcNAQELBQADggGBACJk5QKCTAs/4+vXtvsv+E20
GULwSRWERwOTEy+KFz8zfAJow21dieku2fCgr+CWGor8DdafWWzj0vZSYp3Gvqak
cdYHqc4hox1c4+Hzv5htcaucThL1mKrBx7KRVVQSQKpTqsNKeHj/ez26BBfxYsGg
OPrgTW1503ZF16JkCMiyQly4P+BN/dbKBCZtArbDj6PjmPLJYGAl5J/ts78/f13z
JZVPhRMb8zJsde0eoapkkx8l1uj0x19omWNpBjqwwW830mSjctcoOzJ/noTW41oq
pO1/+iiawO07u4yoQOVvZ9sjrUpCebVX7dbeU0+ns8jFdII/WBtw67DTfb1WkNMD
42rt+IjRW1CrPuuu1jhxItBM8/I0tSOkpiOaw9ZMx39JEJ+pg+foiZ/VOBa3Yhoa
oNnyRjS0tEmFBxqC69BFdDn7NwfkoiKME/jyqHA9EngA1wdj/D5W2xmdbI/ZW19i
eqc5AlRggd5wg41hIh+fpmUgT+97cHahFbe5DdPFfw==
-----END CERTIFICATE-----)PEM";
