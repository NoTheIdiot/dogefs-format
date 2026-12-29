DogeFS formater 

Sooo I made a file system for my main project WindogeOS because every other file system
sucked for specifcally my sanity or praticality.

Just run `compile.py`, just builds the whole thing for you.

Or install with
echo "deb [trusted=yes] https://<your-username>.github.io/mkfs.dogefs/repo ./" | sudo tee /etc/apt/sources.list.d/
sudo apt update
sudo apt install dogefs
