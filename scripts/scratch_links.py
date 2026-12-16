import urllib.request
import re

url = "http://links.twibright.com/download/binaries/gnu-linux/"
html = urllib.request.urlopen(url).read().decode('utf-8')
matches = re.findall(r'href="([^"]+)"', html)
for m in matches:
    print(m)
